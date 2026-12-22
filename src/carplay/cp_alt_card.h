/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Valentin Radu. GNU GPL version 3 with the additional permission in NOTICE.md (GPLv3 parts). */
/* cp_alt_card.h: CarPlay's instrument-cluster turn card, read off the iPhone's second screen (AltScreen, cp_alt.c).
 *
 * nbt_carplay declares a second display of 1280 x 200 pixels (292 x 46 mm) and asks for the turn card alone
 * (maps:/car/instrumentcluster/instructioncard): the navigation app (Waze, 2026-12-19) draws there its card only, the
 * same at every turn, on a plain dark grey (37):
 *
 *   the card   the turn's icon at the left (x 35..120), the distance right of it (white, digits 27 high: "380 m",
 *              "2,1 km"), the street under both from x 27 ("Str. Jean Steriadi", grey 202) or, beside a tall icon,
 *              under the distance. A roundabout is a ring broken into grey arcs with the exit's number inside. Without
 *              a distance: "Proceed to route" (no guidance).
 *   the bar    rows 134..199 lighter (69) when there is more: "and then" or the street after, with the next turn's
 *              icon at the right edge (x > 1180); or the lanes in the middle (one icon each between thin ticks, white
 *              the lanes to take, grey the others).
 *
 * Everything is matched against templates as recorded (cp_alt_tpl.h, scripts/alt_card_templates.py): at that size each
 * glyph is drawn the same, up to antialiasing at a fraction of a pixel. A component is compared as its ink's strength
 * (0..255 of its strongest pixel) with each template of its kind and about its size, shifted by up to a pixel; the
 * nearest wins if close enough. The marks are told by where they sit and where their ink lies (ac_mark, ac_accent: the
 * Latin alphabets' accents, š č ž ė ū ę ų, â ș, é, ö; not ß æ ø ł), a point by the baseline.
 *
 * Results as nav.state (cp_iap2.c): Android Auto's maneuver numbers (sn_icon's: 0 straight, 5 / 6 slight, 7 / 8 turn,
 * 11 U-turn, 34 roundabout), a roundabout's angle as Android Auto's (90 right, 180 straight on, 270 left) only where
 * its icon shows the way (a ring with a number has none: its number in exit_no), unit 1 m, 3 km. Pure: no allocation, no I/O; host-tested (test_alt_card_host.c). */
#ifndef CP_ALT_CARD_H
#define CP_ALT_CARD_H
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cp_alt_tpl.h"

#define AC_W 1280
#define AC_H 200
#define AC_INK 40         /* ink: this much from the background */
#define AC_MAXC 600       /* components in one area */
#define AC_EDGE 4         /* round a component's box: as far as a template reaches over it (slack 4, a shift of 1) */
#define AC_ROW (64 + 2 * AC_EDGE)
#define AC_A(x, y) ac.a[((y) + AC_EDGE) * AC_ROW + (x) + AC_EDGE]
#define AC_MATCH 26       /* accepted: at most this % of the ink differs from the template's */
#define AC_LOOSE 34       /* or, a letter rendered from Inter (not seen in the recordings), this far and no other near */

#define AC_WAITING 2   /* ac_result.status: "Rerouting" or "Proceed to route" (cp_alt_pub.h keeps the last card) */
#define AC_OTHER 3     /* no card but something else (a card sliding, Waze's words in another language: kept for a while) */
#define AC_UNKNOWN (-1)   /* ac_result.type: an icon not known (cp_alt.c keeps its picture, nbt_cluster draws no arrow) */

struct ac_result {
    int status;           /* 1: a turn card was read; AC_WAITING: Waze has no route yet (ac_words), no card */
    int type, angle, has_angle, unit, exit_no, type2;
    long dist_m;
    char dist_text[12];
    char road[128];
    char lanes[40];
    int left_out;             /* letters of the street not known (cp_alt.c keeps the picture; not compared) */
};

struct ac_comp {
    short x0, y0, x1, y1;
    int peak, n;
};

static struct {
    const uint8_t* y;
    int stride, bg, top, h;   /* the area: rows top..top+h-1 */
    int nc;
    struct ac_comp c[AC_MAXC];
    uint16_t lab[AC_W * AC_H];
    int q[AC_W * AC_H];
    uint8_t a[AC_ROW * AC_ROW];   /* a component's ink strength, its box at AC_EDGE, AC_EDGE, nothing around it */
    int flip;                 /* ac_crop: left for right */
    int row[AC_ROW], sum;     /* the ink in each of its rows, and in all */
    int tsum[AC_NTPL];        /* the ink in each template, once counted */
    char words[48];           /* what a picture without a card says (ac_words), for the log */
    int margin;               /* the last match: how much nearer than the next letter's */
    struct {                  /* matches already made: the iPhone draws a glyph the same pixel for pixel each time */
        uint32_t key;
        short t, diff, margin;
    } memo[1024];
} ac;

static int ac_med(const uint8_t* row, int step)
{
    int hist[256] = {0}, n = 0, i;
    for (int x = step / 2; x < AC_W; x += step, ++n)
        ++hist[row[x]];
    for (i = 0; i < 256 && n > 0; ++i)
        if ((n -= 2 * hist[i]) <= 0)
            break;
    return i;
}

/* rows top..top+h-1 against bg as 8-connected components; -1 when too many (no card: a map, a picture) */
static int ac_label(int top, int h, int bg)
{
    ac.top = top;
    ac.h = h;
    ac.bg = bg;
    ac.nc = 0;
    for (int yy = 0; yy < h; ++yy) {
        const uint8_t* row = ac.y + (top + yy) * ac.stride;
        uint16_t* l = ac.lab + yy * AC_W;
        for (int x = 0; x < AC_W; ++x)
            l[x] = abs(row[x] - bg) > AC_INK ? 0xffff : 0;
    }
    for (int i = 0; i < AC_W * h; ++i) {
        if (ac.lab[i] != 0xffff)
            continue;
        if (ac.nc == AC_MAXC)
            return -1;
        struct ac_comp* c = &ac.c[ac.nc++];
        int n = 0, head = 0;
        c->x0 = c->x1 = (short)(i % AC_W);
        c->y0 = c->y1 = (short)(i / AC_W);
        c->peak = c->n = 0;
        ac.lab[i] = (uint16_t)ac.nc;
        ac.q[n++] = i;
        while (head < n) {
            const int p = ac.q[head++], x = p % AC_W, yy = p / AC_W;
            const int v = abs(ac.y[(top + yy) * ac.stride + x] - bg);
            if (v > c->peak)
                c->peak = v;
            ++c->n;
            if (x < c->x0) c->x0 = (short)x;
            if (x > c->x1) c->x1 = (short)x;
            if (yy < c->y0) c->y0 = (short)yy;
            if (yy > c->y1) c->y1 = (short)yy;
            for (int dy = -1; dy <= 1; ++dy)
                for (int dx = -1; dx <= 1; ++dx) {
                    const int xx = x + dx, y2 = yy + dy;
                    if (xx >= 0 && y2 >= 0 && xx < AC_W && y2 < h && ac.lab[y2 * AC_W + xx] == 0xffff) {
                        ac.lab[y2 * AC_W + xx] = (uint16_t)ac.nc;
                        ac.q[n++] = y2 * AC_W + xx;
                    }
                }
        }
    }
    for (int k = 0; k < ac.nc; ++k) {   /* rows of the picture from here on */
        ac.c[k].y0 = (short)(ac.c[k].y0 + top);
        ac.c[k].y1 = (short)(ac.c[k].y1 + top);
    }
    return ac.nc;
}

#define AC_CW(c) ((c)->x1 - (c)->x0 + 1)
#define AC_CH(c) ((c)->y1 - (c)->y0 + 1)

/* the ink strength of components ks (indices into ac.c; other ink in the box left out) in the box x0..x1, y0..y1 into
 * ac.a, 255 = their strongest pixel; 0 if the box is too big */
static int ac_crop(int x0, int y0, int x1, int y1, const int* ks, int nk)
{
    const int w = x1 - x0 + 1, h = y1 - y0 + 1;
    int peak = 1;
    if (w > 64 || h > 64 || w < 1 || h < 1)
        return 0;
    for (int i = 0; i < nk; ++i)
        if (ac.c[ks[i]].peak > peak)
            peak = ac.c[ks[i]].peak;
    memset(ac.a, 0, sizeof(ac.a));
    memset(ac.row, 0, sizeof(ac.row));
    ac.sum = 0;
    for (int yy = 0; yy < h; ++yy) {
        for (int x = 0; x < w; ++x) {
            const uint16_t l = ac.lab[(y0 + yy - ac.top) * AC_W + x0 + x];
            int in = 0;
            for (int i = 0; i < nk && !in; ++i)
                in = l == ks[i] + 1;
            const int v = in ? abs(ac.y[(y0 + yy) * ac.stride + x0 + x] - ac.bg) * 255 / peak : 0;
            ac.row[yy + AC_EDGE] += AC_A(ac.flip ? w - 1 - x : x, yy) = (uint8_t)(v > 255 ? 255 : v);
        }
        ac.sum += ac.row[yy + AC_EDGE];
    }
    return 1;
}

/* how far ac.a (w x h) is from template t, in % of the ink: the best of shifts by up to a pixel, centred (that shift
 * in *bx, *by); most if none is nearer than that. The ink (the stronger of the two at each pixel) is half of both sums
 * and the difference; a shift is left as soon as its rows so far are too far off (most templates in their first rows:
 * a reading took 105 to 165 ms on the F10, 2026-12-22) */
static int ac_diff(int n, int w, int h, int most, int* bx, int* by)
{
    const struct act* t = &ac_tpl[n];
    const int cx = (w - t->w) / 2, cy = (h - t->h) / 2;
    *bx = cx;
    *by = cy;
    if (!ac.tsum[n])
        for (int i = 0; i < t->w * t->h; ++i)
            ac.tsum[n] += t->a[i];
    const int sum = ac.sum + ac.tsum[n];
    for (int oy = cy - 1; oy <= cy + 1; ++oy)
        for (int ox = cx - 1; ox <= cx + 1; ++ox) {
            int diff = ac.sum;   /* the rows beside the template; those under it one after the other */
            for (int ty = 0; ty < t->h; ++ty)
                diff -= ac.row[oy + ty + AC_EDGE];
            for (int ty = 0; ty < t->h && 200 * diff < most * (sum + diff); ++ty) {
                const uint8_t *a = &AC_A(ox, oy + ty), *b = t->a + ty * t->w;
                diff += ac.row[oy + ty + AC_EDGE];
                for (int x = 0; x < t->w; ++x)
                    diff += abs(a[x] - b[x]) - a[x];
            }
            if (200 * diff < most * (sum + diff)) {
                most = 200 * diff / (sum + diff);
                *bx = ox;
                *by = oy;
            }
        }
    return most;
}

static int ac_at(const struct act* t, int x, int y) { return x >= 0 && y >= 0 && x < t->w && y < t->h ? t->a[y * t->w + x] : 0; }

/* of two close templates, the one the component agrees with where the two differ (G and C: G's bar; Q and O: Q's tail;
 * a recorded C is otherwise nearer an unseen G than Inter's G is, test cards drawn with the iPhone's font) */
static int ac_split(const struct act* t1, int x1, int y1, const struct act* t2, int x2, int y2, int w, int h)
{
    long s1 = 0, s2 = 0;
    for (int yy = -2; yy < h + 2; ++yy)
        for (int x = -2; x < w + 2; ++x) {
            const int a = AC_A(x, yy);
            const int b1 = ac_at(t1, x - x1, yy - y1), b2 = ac_at(t2, x - x2, yy - y2), wgt = abs(b1 - b2);
            s1 += (long)wgt * abs(a - b1);
            s2 += (long)wgt * abs(a - b2);
        }
    return s2 < s1;   /* 1: the second */
}

/* the nearest template of a kind to components ks (their box), with its difference (that of the nearest of all); -1 if
 * none about its size. A recorded template counts 4 nearer than a rendered one. The nearest of up to four letters
 * within 14 of it are told apart where they differ (ac_split, the winner against the next): a recorded C is nearer an
 * unseen G than Inter's G is, a recorded O nearer a Q (test cards drawn with the iPhone's font) */
static int ac_match(int kind, const int* ks, int nk, int slack, int* diff)
{
    enum { TOP = 4 };
    int x0 = AC_W, y0 = AC_H, x1 = -1, y1 = -1, top[TOP], td[TOP], tx[TOP], ty[TOP], nt = 0;
    for (int i = 0; i < nk; ++i) {
        const struct ac_comp* c = &ac.c[ks[i]];
        if (c->x0 < x0) x0 = c->x0;
        if (c->y0 < y0) y0 = c->y0;
        if (c->x1 > x1) x1 = c->x1;
        if (c->y1 > y1) y1 = c->y1;
    }
    *diff = 100;
    const int w = x1 - x0 + 1, h = y1 - y0 + 1;
    if (!ac_crop(x0, y0, x1, y1, ks, nk))
        return -1;
    uint32_t key = 2166136261u;   /* FNV-1a of the kind, the size and the ink; 0 is no entry */
    key = (key ^ (uint32_t)(kind | slack << 4 | w << 8 | h << 16)) * 16777619u;
    for (int i = 0; i < w * h; ++i)
        key = (key ^ AC_A(i % w, i / w)) * 16777619u;
    key |= 1;
    const unsigned slot = (key >> 7) % (sizeof(ac.memo) / sizeof(ac.memo[0]));
    if (ac.memo[slot].key == key) {
        *diff = ac.memo[slot].diff;
        ac.margin = ac.memo[slot].margin;
        return ac.memo[slot].t;
    }
    /* the nearest template of each of the TOP nearest labels, nearest first; for a street's letter that none is near
     * enough to once more, a pixel more or less in size: a faint edge makes a letter recorded once a row or two bigger
     * (the F10, 2026-12-22: "Tiškevičiaus g." lost its g now and then) */
    for (int n = 0; n < 2 * AC_NTPL; ++n) {
        const int i = n % AC_NTPL, again = n >= AC_NTPL;
        const struct act* t = &ac_tpl[i];
        const int s = slack + again + (t->src ? 1 : 0);
        if (again && (kind != ACT_STREET || (nt && td[0] <= AC_MATCH)))
            break;
        int ox, oy, j;
        if (t->kind != kind || abs(t->w - w) > s || abs(t->h - h) > s)
            continue;
        for (j = 0; j < nt && strcmp(ac_tpl[top[j]].label, t->label); ++j)
            ;
        const int near = t->src ? 4 : 0;   /* a recorded glyph first */
        const int d = ac_diff(i, w, h, (j < nt ? td[j] : nt == TOP ? td[nt - 1] : 100 + near) - near, &ox, &oy) + near;
        if (j < nt && d >= td[j])
            continue;   /* its label has a nearer template */
        if (j == nt && nt < TOP)
            ++nt;
        else if (j == nt && d >= td[nt - 1])
            continue;
        else if (j == nt)
            j = nt - 1;   /* the farthest label makes room */
        while (j > 0 && td[j - 1] > d) {
            top[j] = top[j - 1];
            td[j] = td[j - 1];
            tx[j] = tx[j - 1];
            ty[j] = ty[j - 1];
            --j;
        }
        top[j] = i;
        td[j] = d;
        tx[j] = ox;
        ty[j] = oy;
    }
    if (!nt) {
        ac.memo[slot].key = key;
        ac.memo[slot].t = -1;
        ac.memo[slot].diff = 100;
        ac.memo[slot].margin = 100;
        return -1;
    }
    int win = 0;
    for (int j = 1; j < nt && td[j] - td[0] <= 14; ++j)
        if (ac_split(&ac_tpl[top[win]], tx[win], ty[win], &ac_tpl[top[j]], tx[j], ty[j], w, h))
            win = j;
#ifdef AC_TRACE
    if (kind == ACT_STREET)
        fprintf(stderr, "match %dx%d at %d,%d:%s%s %d, %s %d, %s %d -> %s\n", w, h, x0, y0, "", ac_tpl[top[0]].label,
                td[0], nt > 1 ? ac_tpl[top[1]].label : "-", nt > 1 ? td[1] : 0, nt > 2 ? ac_tpl[top[2]].label : "-",
                nt > 2 ? td[2] : 0, ac_tpl[top[win]].label);
#endif
    *diff = td[0];
    ac.margin = nt > 1 ? td[1] - td[0] : 100;
    ac.memo[slot].key = key;
    ac.memo[slot].t = (short)top[win];
    ac.memo[slot].diff = (short)td[0];
    ac.memo[slot].margin = (short)ac.margin;
    return top[win];
}

static int ac_match1(int kind, int k, int slack, int* diff) { return ac_match(kind, &k, 1, slack, diff); }

/* component k's box around its ink in rows y0..y1 only */
static void ac_cut(int k, int y0, int y1)
{
    struct ac_comp* c = &ac.c[k];
    int x0 = c->x1, x1 = c->x0;
    for (int yy = y0; yy <= y1; ++yy)
        for (int x = c->x0; x <= c->x1; ++x)
            if (ac.lab[(yy - ac.top) * AC_W + x] == k + 1) {
                if (x < x0) x0 = x;
                if (x > x1) x1 = x;
            }
    c->x0 = (short)x0;
    c->x1 = (short)x1;
    c->y0 = (short)y0;
    c->y1 = (short)y1;
}

/* ---- the distance ---- */

struct ac_line {
    int k[24], n, x0, x1, y0, y1;
    char text[16];
};

/* the distance: white components on one baseline, digits (a point or a comma between) then a unit a space off, the first
 * such from the left */
static int ac_distance(struct ac_line* d, int strong)
{
    int ord[AC_MAXC], n = 0;
    for (int k = 0; k < ac.nc; ++k)   /* the strong components a glyph high or a point, by x */
        if (ac.c[k].peak >= strong && AC_CH(&ac.c[k]) <= 32 && AC_CW(&ac.c[k]) <= 40) {
            int j = n++;
            while (j > 0 && ac.c[ord[j - 1]].x0 > ac.c[k].x0) {
                ord[j] = ord[j - 1];
                --j;
            }
            ord[j] = k;
        }
    for (int s = 0; s < n; ++s) {
        const struct ac_comp* c0 = &ac.c[ord[s]];
        int diff, t;
        if (AC_CH(c0) < 22 || (t = ac_match1(ACT_DIST, ord[s], 1, &diff)) < 0 || diff > AC_MATCH ||
            ac_tpl[t].label[0] < '0' || ac_tpl[t].label[0] > '9')
            continue;
        const int base = c0->y1, h = AC_CH(c0);
        int len = 0, digits = 0, unit = 0, last = c0->x0 - 1;
        d->n = 0;
        d->x0 = c0->x0;
        d->y0 = c0->y0;
        d->y1 = base;
        for (int j = s; j < n && len < 14; ++j) {
            const struct ac_comp* c = &ac.c[ord[j]];
            const int gap = c->x0 - last - 1;
            if (gap > h || c->y0 > base + 4 || c->y1 < base - h)
                break;   /* too far off, or not on this line */
            if ((t = ac_match1(ACT_DIST, ord[j], 1, &diff)) < 0 || diff > AC_MATCH)
                break;
            const char l = ac_tpl[t].label[0];
            if (l >= '0' && l <= '9') {
                if (unit || (digits && gap > h / 3))
                    break;
                ++digits;
            } else if (l == ',' || l == '.') {
                if (unit || !digits)
                    break;
            } else if (!unit) {
                if (gap < 5)
                    break;   /* the unit stands a space off the number */
                unit = 1;
            } else if (gap > 4)
                break;
            d->text[len++] = l;
            d->k[d->n++] = ord[j];
            last = c->x1;
            d->x1 = c->x1;
            if (c->y0 < d->y0 && l != ',' && l != '.')
                d->y0 = c->y0;
        }
        d->text[len] = 0;
        if (digits && unit)
            return 1;
    }
    return 0;
}

/* "380m" -> r (dist_text "380", unit, metres) */
static int ac_parse_distance(const char* s, struct ac_result* r)
{
    char num[12];
    int n = 0;
    while (*s && n < 11 && ((*s >= '0' && *s <= '9') || *s == ',' || *s == '.'))
        num[n++] = *s++;
    num[n] = 0;
    if (!n)
        return 0;
    if (!strcmp(s, "m"))
        r->unit = 1;
    else if (!strcmp(s, "km"))
        r->unit = 3;
    else
        return 0;
    strcpy(r->dist_text, num);
    double v = 0, f = 0, scale = 1;
    for (const char* p = num; *p; ++p)
        if (*p == ',' || *p == '.')
            f = 1;
        else if (f) {
            scale /= 10;
            v += (*p - '0') * scale;
        } else
            v = v * 10 + (*p - '0');
    r->dist_m = (long)(v * (r->unit == 3 ? 1000 : 1) + 0.5);
    return 1;
}

/* ---- the icon ---- */

static int ac_label_type(const char* l, struct ac_result* r)
{
    if (l[0] == 'R') {   /* a roundabout without its number: R180 passed straight on, R90 to the right */
        r->type = 34;
        r->angle = atoi(l + 1);
        r->has_angle = 1;
        return 1;
    }
    if (l[0] == 'T' || l[0] == 'U') {
        r->type = atoi(l + 1);
        return 1;
    }
    return 0;
}

/* the turn that components ks show, an icon of that kind or, being none, the mirror image of one (the recorded drive had
 * no slight turn to the left: the F10's card without a symbol, 2026-12-22); not of a roundabout's, whose traffic would go
 * round the other way */
static int ac_turn(int kind, const int* ks, int nk, struct ac_result* r)
{
    int t = -1, diff;
    for (ac.flip = 0; ac.flip < 2; ++ac.flip) {
        t = ac_match(kind, ks, nk, 3, &diff);
        if (t >= 0 && diff <= AC_MATCH + 8 && (!ac.flip || ac_tpl[t].label[0] != 'R'))
            break;
    }
    const int flipped = ac.flip;   /* 2: neither */
    ac.flip = 0;
    if (flipped > 1 || !ac_label_type(ac_tpl[t].label, r))
        return 0;
    if (flipped && r->type)   /* 5 / 6, 7 / 8, 11 / 12: left odd, right even */
        r->type += r->type & 1 ? 1 : -1;
    return 1;
}

/* the icon left of the distance: its components; a ring of arcs with a digit inside, or one icon */
/* Waze's destination card (2026-12-21, the iPhone through ChairPlay with the car's AltScreen declaration): its icon, a
 * round chequered flag with a pin, stands above the distance in the middle of the card (x about 600..680, y 18..97),
 * nothing left of the distance; the destination's name is the street line under it. Taken by where it stands and its
 * shape (a roughly square group about 80 pixels across): Android Auto's destination, 39 (cp_iap2.c's arrival). */
static int ac_destination(const struct ac_line* d, struct ac_result* r)
{
    int x0 = AC_W, y0 = AC_H, x1 = -1, y1 = -1, n = 0;
    for (int k = 0; k < ac.nc; ++k) {
        const struct ac_comp* c = &ac.c[k];
        const int cx = (c->x0 + c->x1) / 2;
        if (c->y1 < d->y0 - 2 && cx > AC_W * 2 / 5 && cx < AC_W * 3 / 5) {
            ++n;
            if (c->x0 < x0) x0 = c->x0;
            if (c->y0 < y0) y0 = c->y0;
            if (c->x1 > x1) x1 = c->x1;
            if (c->y1 > y1) y1 = c->y1;
        }
    }
    const int w = x1 - x0 + 1, h = y1 - y0 + 1;
    if (!n || w < 50 || w > 130 || h < 50 || h > 130 || w * 10 < h * 7 || h * 10 < w * 7)
        return 0;
    r->type = 39;
    r->angle = r->has_angle = r->exit_no = 0;
    return 1;
}

/* whether other ink stands around component k as a ring: 16 ways out of its middle, up to right; 10 meet some, 2 at
 * least in each quarter (the ring may be broken into arcs), all about as far */
static int ac_ringed(int k, int right)
{
    static const signed char way[16][2] = {{63, 12}, {53, 36}, {36, 53}, {12, 63}, {-12, 63}, {-36, 53}, {-53, 36}, {-63, 12},
                                           {-63, -12}, {-53, -36}, {-36, -53}, {-12, -63}, {12, -63}, {36, -53}, {53, -36}, {63, -12}};
    const struct ac_comp* c = &ac.c[k];
    const int cx = (c->x0 + c->x1) / 2, cy = (c->y0 + c->y1) / 2 - ac.top;
    int hit[4] = {0}, all = 0, near = 99, far = 0;
    for (int i = 0; i < 16; ++i)
        for (int o = 8; o <= 48; ++o) {
            const int x = cx + way[i][0] * o / 64, yy = cy + way[i][1] * o / 64;
            if (x < 0 || x >= right || yy < 0 || yy >= ac.h)
                break;
            const int l = ac.lab[yy * AC_W + x];
            if (!l || l == k + 1)
                continue;
            ++hit[i / 4];
            ++all;
            if (o < near) near = o;
            if (o > far) far = o;
            break;
        }
    return all >= 10 && hit[0] > 1 && hit[1] > 1 && hit[2] > 1 && hit[3] > 1 && far * 2 <= near * 3;
}

static int ac_icon(const struct ac_line* d, struct ac_result* r)
{
    int ks[32], nk = 0, x0 = AC_W, y0 = AC_H, x1 = -1, y1 = -1;
    for (int k = 0; k < ac.nc && nk < 32; ++k) {
        const struct ac_comp* c = &ac.c[k];
        const int cy = (c->y0 + c->y1) / 2;
        if (c->x1 < d->x0 - 4 && c->x0 >= 8 && cy >= d->y0 - 30 && cy <= d->y1 + 30 && c->x0 > d->x0 - 140) {
            ks[nk++] = k;
            if (c->x0 < x0) x0 = c->x0;
            if (c->y0 < y0) y0 = c->y0;
            if (c->x1 > x1) x1 = c->x1;
            if (c->y1 > y1) y1 = c->y1;
        }
    }
    if (!nk)
        return ac_destination(d, r);
    /* a roundabout: a digit with a ring around it (ac_ringed), closed or of arcs, or, as recorded, in the middle of
     * three parts and more and read. Its number not read: still a roundabout, exit_no 0. The thin digits seen were 1
     * and 3, the others are Inter's: on 540 rings drawn with five other fonts none is read wrong 8 clear of the next
     * digit (at most 6: 8 as 3) */
    for (int i = 0; i < nk; ++i) {
        const struct ac_comp* c = &ac.c[ks[i]];
        const int mx = (x0 + x1) / 2, my = (y0 + y1) / 2;
        int diff;
        if (AC_CH(c) < 12 || AC_CH(c) > 24 || AC_CW(c) > 20)
            continue;
        const int ringed = ac_ringed(ks[i], d->x0 - 4);
        if (!ringed && (nk < 3 || c->x0 > mx || c->x1 < mx || c->y0 > my || c->y1 < my))
            continue;
        const int t = ac_match1(ACT_RING, ks[i], 2, &diff), read = t >= 0 && diff <= AC_MATCH + 18 && ac.margin >= 8;
        if (!ringed && !read)
            continue;
        r->type = 34;
        r->exit_no = read ? atoi(ac_tpl[t].label) : 0;
        r->angle = 0;       /* the ring shows its number, not where the exit lies: no angle (nbt_cluster makes */
        r->has_angle = 0;   /* a way of the number on a 6WB and draws its own ring with it on a 6WA) */
        return 1;
    }
    /* one icon: its biggest component, with what lies in its box (a grey side road, the ring it passes) */
    int big = ks[0];
    for (int i = 1; i < nk; ++i)
        if (ac.c[ks[i]].n > ac.c[big].n)
            big = ks[i];
    int parts[32], np = 0;
    for (int i = 0; i < nk; ++i) {
        const struct ac_comp* c = &ac.c[ks[i]], *b = &ac.c[big];
        if (c->x0 >= b->x0 - 2 && c->x1 <= b->x1 + 2 && c->y0 >= b->y0 - 2 && c->y1 <= b->y1 + 2)
            parts[np++] = ks[i];
    }
    if (ac_turn(ACT_ICON, parts, np, r))
        return 1;
    r->type = AC_UNKNOWN;   /* an icon none of ours (Waze's destination flag, 2026-12-19): the card still counts */
    r->angle = r->has_angle = r->exit_no = 0;
    return 1;
}

/* ---- the street ---- */

static void ac_put(char* out, int* len, int cap, const char* s)
{
    const int n = (int)strlen(s);
    if (*len + n < cap) {
        memcpy(out + *len, s, (size_t)n);
        *len += n;
        out[*len] = 0;
    }
}

/* what stands over a letter (AC_LOW: a caron or a breve, no letter has both), under it, or hangs on it (AC_HOOK: an
 * ogonek or a cedilla, one component with its letter) */
enum { AC_NONE, AC_DOT, AC_DOTS, AC_TIP, AC_LOW, AC_LINE, AC_TILDE, AC_RING, AC_ACUTE, AC_ACUTES, AC_GRAVE, AC_COMMA, AC_HOOK };

/* the letter with its mark, 0 if there is none such (the F10, 2026-12-22: "Abiejų Tautų" was read as "Abie Tautq",
 * "Tiškevičiaus" as "Tiskeviciaus": until then only Romanian's letters) */
static const char* ac_accent(const char* l, int mark)
{
    static const char* const with[] = {   /* the plain letter, then the one with the mark (two bytes) */
        "", "eėzżEĖZŻIİ", "aäeëiïoöuüAÄEËIÏOÖUÜ", "aâeêiîoôuûAÂEÊIÎOÔUÛ", "aăgğcčdďeěnňrřsštťzžAĂGĞCČDĎEĚNŇRŘSŠTŤZŽ",
        "aāeēiīoōuūAĀEĒIĪOŌUŪ", "aãnñoõeēiīuūAÃNÑOÕEĒIĪUŪ", "aåuůAÅUŮ", "aácćeéiínńoósśuúyýzźAÁCĆEÉIÍNŃOÓSŚUÚYÝZŹ",
        "oőuűOŐUŰ", "aàeèiìoòuùAÀEÈIÌOÒUÙ", "aącçeęiįkķlļnņrŗsștțuųAĄCÇEĘGĢIĮKĶLĻNŅRŖSȘTȚUŲ", "aąeęiįuųcçsşAĄEĘIĮUŲCÇSŞ" };
    static char out[3];
    const char c = l[0] == '|' ? 'i' : l[0];
    if (c == 'i' && mark == AC_DOT)
        return "i";
    for (const char* p = with[mark]; *p; p += 3)
        if (*p == c && !l[1]) {
            memcpy(out, p + 1, 2);
            return out;
        }
    return 0;
}

/* which mark over a letter component k is, by the height its ink lies at in its left, middle and right third (Inter's
 * marks at the street's size, in eighths of a pixel: an acute 19 13 4, a caron 8 16 5, a circumflex 16 8 19, a macron
 * and a dot the same everywhere) */
static int ac_mark(int k)
{
    const struct ac_comp* c = &ac.c[k];
    const int w = AC_CW(c), h = AC_CH(c);
    int n[3] = {1, 1, 1}, at[3] = {0};
    if (!ac_crop(c->x0, c->y0, c->x1, c->y1, &k, 1))
        return AC_NONE;
    for (int yy = 0; yy < h; ++yy)
        for (int x = 0; x < w; ++x) {
            n[x * 3 / w] += AC_A(x, yy);
            at[x * 3 / w] += AC_A(x, yy) * yy * 8;
        }
    const int left = at[0] / n[0], mid = at[1] / n[1], right = at[2] / n[2], low = mid - (left + right) / 2;
    if (low >= 5 || low <= -5)
        return low > 0 ? AC_LOW : AC_TIP;
    if (left - right >= 8 || right - left >= 8)
        return left > right ? AC_ACUTE : AC_GRAVE;
    return w <= 6 ? AC_DOT : h <= 3 ? AC_LINE : h <= 5 ? AC_TILDE : AC_RING;
}

/* the street: the weak (grey) components under the distance's top, on one baseline; its letters first, then the marks
 * over, under or beside them (a mark may start left of its letter) */
static void ac_street(const struct ac_line* d, int strong, struct ac_result* r)
{
    int ord[AC_MAXC], n = 0, base = -1, votes[AC_H] = {0};
    r->road[0] = 0;
    for (int k = 0; k < ac.nc; ++k) {
        const struct ac_comp* c = &ac.c[k];
        if (c->peak >= strong || c->y0 <= d->y1 - 2 || c->x0 < 12 || AC_CH(c) > 30)
            continue;
        if (AC_CH(c) >= 14)
            ++votes[c->y1];
        int j = n++;
        while (j > 0 && ac.c[ord[j - 1]].x0 > c->x0) {
            ord[j] = ord[j - 1];
            --j;
        }
        ord[j] = k;
    }
    for (int yy = 1, most = 0; yy < AC_H; ++yy)   /* the baseline: where most letters end (1 px either way) */
        if (votes[yy] + votes[yy - 1] > most) {
            most = votes[yy] + votes[yy - 1];
            base = yy;
        }
    if (base < 0)
        return;
    for (int yy = base > 7 ? base - 7 : 1, under_it = base, most = (votes[base] + votes[base - 1] + 2) / 3; yy <= under_it - 4; ++yy)
        if (votes[yy] + votes[yy - 1] >= most) {   /* no letter ends above the line: what ended lower were ogoneks, g, p */
            most = votes[yy] + votes[yy - 1] + 1;  /* ("Žąsų g.") */
            base = yy;
        }
    int glyph[64], ng = 0, over[64] = {0}, under[64] = {0}, unknown = 0, started = 0, len = 0, prev_x1 = -1;
    const char* lab[64];
    char out[128];
    out[0] = 0;
    for (int i = 0; i < n && ng < 64; ++i) {   /* the letters */
        struct ac_comp* c = &ac.c[ord[i]];
        const struct ac_comp whole = *c;
        const int w = AC_CW(c);
        int diff, t, h = AC_CH(c), mark = AC_NONE;
        if (c->y1 < base - 24 || c->y0 > base + 8 || (w <= 12 && h <= 7))
            continue;   /* not this line, or a mark */
        t = ac_match1(ACT_STREET, ord[i], 1, &diff);
        /* one component with its mark: read without what hangs under the line (an ogonek, j's hook), or without what
         * touches its top, a small letter's or a capital's */
        for (int part = 0; part < 3 && diff >= 10; ++part) {
            const int margin = ac.margin, y0 = part == 0 ? whole.y0 : base - (part == 1 ? 16 : 20), y1 = part ? whole.y1 : base;
            int diff2, m = AC_HOOK;
            if (whole.y1 - y1 < 3 && y0 - whole.y0 < 3)
                continue;
            ac_cut(ord[i], y0, y1);
            const struct ac_comp rest = *c;
            const int t2 = ac_match1(ACT_STREET, ord[i], 1, &diff2), stem = t2 >= 0 && !strcmp(ac_tpl[t2].label, "STEM");
            const int margin2 = ac.margin;
            *c = whole;
            if (part) {
                ac_cut(ord[i], whole.y0, y0 - 1);
                m = stem ? AC_NONE : ac_mark(ord[i]);
            } else if (stem) {   /* j's hook ends left of the stem, an ogonek under it */
                ac_cut(ord[i], whole.y1 - 1, whole.y1 - 1);
                if (c->x0 + c->x1 <= rest.x0 + rest.x1 - 2)
                    m = 'j';
            }
            *c = whole;
            if (diff2 + 4 < diff && (m == 'j' || ac_accent(stem ? AC_CH(&rest) <= 17 ? "|" : "I" : t2 < 0 ? "" : ac_tpl[t2].label, m))) {
                t = t2;
                diff = diff2;
                ac.margin = margin2;
                h = AC_CH(&rest);
                mark = m;
            } else
                ac.margin = margin;
        }
        if (t < 0 || (diff > AC_MATCH && !(ac_tpl[t].src && diff <= AC_LOOSE && ac.margin >= 15))) {
            if (!started)
                continue;   /* a sign or a symbol before the street (a road's shield) */
            mark = AC_NONE;
            lab[ng] = "";   /* not known (Waze's " \xe2\x80\xa2 " or an arrow between two streets): left out, its place
                             * still apart from the next letter (owner 2026-12-19: no "?" in the cluster) */
            ++unknown;
            r->left_out += h >= 14;   /* a letter's height, no " \xe2\x80\xa2 " */
        } else {
            lab[ng] = ac_tpl[t].label;
            if (!strcmp(lab[ng], "STEM"))   /* i's stem (an x high), l (above a capital), I */
                lab[ng] = mark == 'j' ? "j" : h <= 17 ? "|" : h >= 21 ? "l" : "I";
        }
        started = 1;
        *(mark == AC_HOOK ? &under[ng] : &over[ng]) = mark == 'j' ? AC_NONE : mark;
        glyph[ng++] = ord[i];
    }
    const int letters = ng;
    for (int i = 0; i < n && ng < 64; ++i) {   /* the marks */
        const struct ac_comp* c = &ac.c[ord[i]];
        const int w = AC_CW(c), h = AC_CH(c);
        if (c->y1 < base - 24 || c->y0 > base + 8 || !(w <= 12 && h <= 7) || !letters ||
            c->x1 < ac.c[glyph[0]].x0 - 2)
            continue;
        int best = -1, ov = -3;
        for (int g = 0; g < letters; ++g) {   /* the letter it overlaps most */
            const struct ac_comp* e = &ac.c[glyph[g]];
            const int o = (c->x1 < e->x1 ? c->x1 : e->x1) - (c->x0 > e->x0 ? c->x0 : e->x0);
            if (o > ov) {
                ov = o;
                best = g;
            }
        }
        if (c->y1 < base - 12 && best >= 0 && ov >= 0) {   /* over the letter; two dots or two acutes: one mark */
            const int m = ac_mark(ord[i]);
            over[best] = over[best] == m && (m == AC_DOT || m == AC_ACUTE) ? m + 1 : m;
        } else if (c->y0 >= base && best >= 0 && ov >= 0)
            under[best] = AC_COMMA;   /* under the letter */
        else if (c->y0 > base - 7 && ov < 0) {   /* on the line, between letters: a point or a comma */
            lab[ng] = c->y1 > base + 2 ? "," : ".";
            glyph[ng++] = ord[i];
        }
    }
    for (int g = letters; g < ng; ++g)   /* the points among the letters, by x */
        for (int j = g; j > 0 && ac.c[glyph[j - 1]].x0 > ac.c[glyph[j]].x0; --j) {
            const int k = glyph[j];
            const char* l = lab[j];
            glyph[j] = glyph[j - 1];
            lab[j] = lab[j - 1];
            glyph[j - 1] = k;
            lab[j - 1] = l;
            const int o = over[j], u = under[j];
            over[j] = over[j - 1];
            under[j] = under[j - 1];
            over[j - 1] = o;
            under[j - 1] = u;
        }
    for (int g = 0; g < ng; ++g) {
        const struct ac_comp* c = &ac.c[glyph[g]];
        if (prev_x1 >= 0 && c->x0 - prev_x1 >= 8)
            ac_put(out, &len, sizeof(out), " ");
        const char* acc = ac_accent(lab[g], under[g] ? under[g] : over[g]);
        if (len && out[len - 1] == ' ' && !lab[g][0])
            ;   /* an unknown glyph after a space: nothing */
        else
            ac_put(out, &len, sizeof(out), acc ? acc : !strcmp(lab[g], "|") ? "i" : lab[g]);
        prev_x1 = c->x1;
    }
    while (len && out[len - 1] == ' ')   /* an unknown glyph last: no space after the street */
        out[--len] = 0;
    for (int i = 0, j = 0;; ++i) {   /* two spaces where an unknown glyph stood between them: one */
        if (out[i] == ' ' && j && out[j - 1] == ' ')
            continue;
        out[j++] = out[i];
        if (!out[i])
            break;
    }
    if (letters && unknown * 4 <= letters)
        strcpy(r->road, out);
}

/* ---- Waze without its route ---- */

/* the white words of a picture without a distance, lower case, a space where letters stand 8 px apart: Waze's
 * "Rerouting" (a spinner under it) and "Proceed to route" while it computes the route again (W1, 2026-12-19: each
 * between the old route's card and the new one's; navigation ended leaves the AltScreen empty). In the distance's
 * font: its templates read most letters (P, r, o, c, e, d, t, u within 9 to 21), the street's the rest (R, n, i); a
 * letter neither knows is "?" */
static void ac_words(int strong, char* out, int cap)
{
    int ord[AC_MAXC], n = 0, votes[AC_H] = {0}, base = -1, len = 0, prev_x1 = -1;
    out[0] = 0;
    for (int k = 0; k < ac.nc; ++k) {
        const struct ac_comp* c = &ac.c[k];
        if (c->peak < strong || AC_CH(c) < 8 || AC_CH(c) > 30 || AC_CW(c) > 40)
            continue;
        if (AC_CH(c) >= 14)
            ++votes[c->y1];
        int j = n++;
        while (j > 0 && ac.c[ord[j - 1]].x0 > c->x0) {
            ord[j] = ord[j - 1];
            --j;
        }
        ord[j] = k;
    }
    for (int yy = 1, most = 0; yy < AC_H; ++yy)   /* the baseline, as the street's */
        if (votes[yy] + votes[yy - 1] > most) {
            most = votes[yy] + votes[yy - 1];
            base = yy;
        }
    for (int i = 0; i < n && base >= 0 && len < cap - 2; ++i) {
        const struct ac_comp* c = &ac.c[ord[i]];
        if (c->y1 < base - 24 || c->y0 > base + 8)
            continue;   /* not this line */
        int dd, ds;
        const int td = ac_match1(ACT_DIST, ord[i], 2, &dd), ts = ac_match1(ACT_STREET, ord[i], 2, &ds);
        const char* l = td >= 0 && dd <= 25 ? ac_tpl[td].label : ts >= 0 && ds <= 45 ? ac_tpl[ts].label : "?";
        char ch = !strcmp(l, "STEM") ? 'i' : l[0] == '0' ? 'o' : l[0];
        if (ch >= 'A' && ch <= 'Z')
            ch = (char)(ch - 'A' + 'a');
        if (prev_x1 >= 0 && c->x0 - prev_x1 >= 8)
            out[len++] = ' ';
        out[len++] = ch;
        out[len] = 0;
        prev_x1 = c->x1;
    }
}

/* whether a and b are at most most letters apart (inserted, left out or changed) */
static int ac_near(const char* a, const char* b, int most)
{
    int row[48], la = (int)strlen(a), lb = (int)strlen(b);
    if (la > 46 || lb > 46 || abs(la - lb) > most)
        return 0;
    for (int j = 0; j <= lb; ++j)
        row[j] = j;
    for (int i = 1; i <= la; ++i) {
        int diag = row[0];
        row[0] = i;
        for (int j = 1; j <= lb; ++j) {
            const int up = row[j], v = diag + (a[i - 1] != b[j - 1]);
            row[j] = v < up + 1 ? (v < row[j - 1] + 1 ? v : row[j - 1] + 1) : (up + 1 < row[j - 1] + 1 ? up + 1 : row[j - 1] + 1);
            diag = up;
        }
    }
    return row[lb] <= most;
}

/* ---- the bar ---- */

static void ac_bar(struct ac_result* r)
{
    int lane[16], nl = 0, nx[16], nn = 0;
    char out[40];
    int len = 0;
    for (int k = 0; k < ac.nc; ++k) {
        const struct ac_comp* c = &ac.c[k];
        if (c->x0 > 1180 && nn < 16)
            nx[nn++] = k;
        else if (c->x0 > 300 && c->x1 < 980 && AC_CH(c) >= 22 && nl < 16) {
            int j = nl++;
            while (j > 0 && ac.c[lane[j - 1]].x0 > c->x0) {
                lane[j] = lane[j - 1];
                --j;
            }
            lane[j] = k;
        }
    }
    out[0] = 0;
    for (int i = 0; i < nl; ++i) {
        int diff;
        const int t = ac_match1(ACT_LANE, lane[i], 3, &diff);
        const int shape = t >= 0 && diff <= AC_MATCH + 8 ? atoi(ac_tpl[t].label + 1) : 1;
        /* to take: some of it white (the bar's grey is 69, its arrows 168 and 255) */
        char one[8];
        const int n = snprintf(one, sizeof(one), "%s%d%c", len ? "," : "", shape, ac.c[lane[i]].peak > 150 ? 'h' : 'o');
        if (len + n < (int)sizeof(out)) {
            memcpy(out + len, one, (size_t)n + 1);
            len += n;
        }
    }
    strcpy(r->lanes, out);
    if (nn) {
        int big = nx[0];
        for (int i = 1; i < nn; ++i)
            if (ac.c[nx[i]].n > ac.c[big].n)
                big = nx[i];
        if (nn >= 3)
            r->type2 = 34;   /* a ring of arcs */
        else {
            struct ac_result x;
            memset(&x, 0, sizeof(x));
            if (ac_turn(ACT_NEXT, nx, nn, &x))
                r->type2 = x.type;
        }
    }
}

/* the card in a picture of the AltScreen (luma, 1280 x 200, stride): 1 and *r if a turn card was read; 0 else, with
 * r->status AC_WAITING when Waze shows it is computing its route (ac_words), AC_OTHER when it shows anything else */
static int ac_read(const uint8_t* y, int stride, struct ac_result* r)
{
    memset(r, 0, sizeof(*r));
    r->type2 = -1;
    ac.y = y;
    ac.stride = stride;
    const int bg = ac_med(y + 2 * stride, 16), barbg = ac_med(y + (AC_H - 2) * stride, 16);
    int bar = AC_H;
    if (abs(barbg - bg) > 12) {   /* the bar: up from the bottom while the rows are its grey */
        while (bar > 60 && abs(ac_med(y + (bar - 1) * stride, 16) - barbg) <= 3)
            --bar;
        if (bar > AC_H - 30)
            bar = AC_H;   /* too low for the bar: no bar */
    }
    if (ac_label(0, bar, bg) <= 0)
        return 0;
    int peak = 0;
    for (int k = 0; k < ac.nc; ++k)
        if (ac.c[k].peak > peak)
            peak = ac.c[k].peak;
    const int strong = peak * 88 / 100;   /* the distance's white; the street's grey is 0.76 of it */
    struct ac_line d;
    if (!ac_distance(&d, strong) || !ac_parse_distance(d.text, r)) {
        char* w = ac.words;
        ac_words(strong, w, sizeof(ac.words));
        memset(r, 0, sizeof(*r));
        r->type2 = -1;   /* no card, the route is coming: the last card stays (cp_alt_pub.h) */
        r->status = ac_near(w, "rerouting", 2) || ac_near(w, "proceed to route", 4) ? AC_WAITING : AC_OTHER;
        return 0;
    }
    if (!ac_icon(&d, r)) {
        memset(r, 0, sizeof(*r));
        r->type2 = -1;
        r->status = AC_OTHER;
        return 0;
    }
    ac_street(&d, strong, r);
    r->status = 1;
    if (bar < AC_H && ac_label(bar, AC_H - bar, barbg) > 0)
        ac_bar(r);
    return 1;
}

#endif

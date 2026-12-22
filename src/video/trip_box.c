// nbt_decoder: the trip computer box: values and drawing
#include "decoder.h"

struct g_panel_t g_panel;

int panel_glyph(unsigned char c)
{
    return c >= 32 && c <= 126 ? c - 32 : c == 0xb0 ? 95 : c >= 1 && c <= 12 ? 95 + c : '?' - 32;
}

static int panel_width(const char* t)
{
    int w = 0;
    for (; *t; ++t)
        w += panel_glyphs[panel_glyph((unsigned char)*t)].advance;
    return w;
}

/* align: 0 left at x, 1 centred on x, 2 right at x */
static void panel_text_at(const char* t, int x, int top, int align)
{
    x -= align == 1 ? panel_width(t) / 2 : align == 2 ? panel_width(t) : 0;
    for (; *t; ++t) {
        const int g = panel_glyph((unsigned char)*t);
        const unsigned char* bits = panel_bits + panel_glyphs[g].offset;
        const int gw = panel_glyphs[g].width, gx = x + panel_glyphs[g].left;
        for (int row = 0; row < PANEL_FONT_HEIGHT; ++row) {
            const int y = top + row;
            if (y < 0 || y >= g_panel.h)
                continue;
            for (int col = 0; col < gw; ++col) {
                const int px = gx + col;
                const unsigned a = bits[row * gw + col];
                if (px < 0 || px >= g_panel.w || !a)
                    continue;
                uint8_t* d = &g_panel.draw[y * g_panel.w + px];
                const unsigned v = PANEL_BG + (PANEL_FG - PANEL_BG) * a / 255;
                if (v > *d)
                    *d = (uint8_t)v;
            }
        }
        x += panel_glyphs[g].advance;
    }
}

int panel_read(const char* path, char* buf, size_t size)
{
    buf[0] = 0;
    const int fd = open(path, O_RDONLY);
    if (fd < 0)
        return 0;
    const ssize_t n = read(fd, buf, size - 1);
    close(fd);
    buf[n > 0 ? n : 0] = 0;
    return n > 0;
}

/* "key=value" line of nbt_knob's file */
static int kombi_value(const char* text, const char* key, int* out)
{
    char k[24];
    snprintf(k, sizeof(k), "%s=", key);
    for (const char* p = text; (p = strstr(p, k)); ++p)
        if (p == text || p[-1] == '\n')
            return sscanf(p + strlen(k), "%d", out) == 1 && *out >= 0;
    return 0;
}

/* a number after "key": on the CDS line that starts with name */
static int cds_value(const char* text, const char* name, const char* key, double* out)
{
    const size_t n = strlen(name);
    for (const char* line = text; line && *line; line = strchr(line, '\n') ? strchr(line, '\n') + 1 : 0) {
        if (strncmp(line, name, n) || line[n] != ' ')
            continue;
        const char* end = strchr(line, '\n');
        char k[40];
        snprintf(k, sizeof(k), "\"%s\":", key);
        const char* p = strstr(line, k);
        if (!p || (end && p > end))
            return 0;
        return sscanf(p + strlen(k), "%lf", out) == 1;
    }
    return 0;
}

/* a filled circle (4 x 4 samples per pixel) in the drawing, level = brightness in percent of the text's */
static void panel_dot(double cx, double cy, double r, int level)
{
    for (int y = (int)(cy - r) - 1; y <= (int)(cy + r) + 1; ++y)
        for (int x = (int)(cx - r) - 1; x <= (int)(cx + r) + 1; ++x) {
            if (y < 0 || y >= g_panel.h || x < 0 || x >= g_panel.w)
                continue;
            int in = 0;
            for (int sy = 0; sy < 4; ++sy)
                for (int sx = 0; sx < 4; ++sx) {
                    const double dx = x + (sx + 0.5) / 4 - cx, dy = y + (sy + 0.5) / 4 - cy;
                    in += dx * dx + dy * dy <= r * r;
                }
            const unsigned v = PANEL_BG + (PANEL_FG - PANEL_BG) * level / 100 * in / 16;
            uint8_t* d = &g_panel.draw[y * g_panel.w + x];
            if (v > *d)
                *d = (uint8_t)v;
        }
}

/* paged box: the page's four lines (two values: one left, one right).
 * v = start, duration, distance, average consumption, average speed, range, tank, instantaneous consumption, outside,
 * coolant, oil, battery */
static void panel_pages(char v[12][40], const int top[4], int L, int R)
{
    static const signed char page[2][4][2] = {
        {{0, 1}, {2, -1}, {3, -1}, {4, -1}},    /* Trip */
        {{5, 6}, {7, -1}, {8, 11}, {9, 10}},    /* Car */
    };
    const int p = g_panel.page == 2;
    for (int line = 0; line < 4; ++line) {
        panel_text_at(v[(int)page[p][line][0]], R, top[line], 0);
        if (page[p][line][1] >= 0)
            panel_text_at(v[(int)page[p][line][1]], L, top[line], 2);
    }
}

void panel_compose(void)
{
    char kombi[256], cds[1200];
    const int have_kombi = panel_read(TRIP_KOMBI_FILE, kombi, sizeof(kombi));
    const int have_cds = panel_read(TRIP_CDS_FILE, cds, sizeof(cds));
    if (!have_kombi && !have_cds)
        return;
    char a[40], b[40], c[40];
    char pg[12][40];   /* paged box: the values, in the order they appear on the pages */
    const int paged = g_panel.paged;
    int v, w;
    double x;
    memset(g_panel.draw, PANEL_BG, sizeof(g_panel.draw));
    const int L = g_panel.w - PANEL_PAD_X, M = g_panel.w / 2, R = PANEL_PAD_X;
    /* title line: "Trip computer" and a rule from after it to the right padding, 2 px, at the height
     * of the lower-case letters' middle, a little dimmer than the text; the four value lines below it */
    {
        /* short-term average speed: a long roller push (nbt_knob) creates /fs/ram3/nbt-cp-avgspeed
         * with its start time and removes it on the next one. From a new start on, driving.speedActual (CDS, km/h) is
         * integrated over time once a second (standing time counts, as in the trip computer's average) and shown at
         * the end of the title line, the rule ending before it. */
        char avg[40] = "";
        {
            static char started[32];
            static double km, secs;
            static long long last;
            char mark[32];
            if (panel_read(NBT_RAM_AVGSPEED, mark, sizeof(mark))) {
                const long long now = now_ms();
                double speed;
                if (strcmp(mark, started)) {   /* a new start */
                    snprintf(started, sizeof(started), "%s", mark);
                    km = secs = 0;
                } else if (now - last > 0 && now - last < 5000) {
                    const double dt = (now - last) / 1000.0;
                    secs += dt;
                    if (cds_value(cds, "driving.speedActual", "speedActual", &speed) && speed > 0)
                        km += speed * dt / 3600.0;
                }
                last = now;
                if (secs >= 1)
                    snprintf(avg, sizeof(avg), I_GAUGE "%.1f km/h", km / secs * 3600.0);
                else
                    strcpy(avg, I_GAUGE "-- km/h");
                {   /* the cluster's overlay menu shows it (nbt_knob) */
                    char now_txt[24];
                    FILE* nf;
                    if (secs >= 1)
                        snprintf(now_txt, sizeof(now_txt), "%.1f\n", km / secs * 3600.0);
                    else
                        strcpy(now_txt, "--\n");
                    if ((nf = fopen(NBT_RAM_AVGSPEED_NOW, "w")) != NULL) {
                        fputs(now_txt, nf);
                        fclose(nf);
                    }
                }
            } else {
                if (started[0])
                    unlink(NBT_RAM_AVGSPEED_NOW);
                started[0] = 0;
            }
        }
        const char* const title = !paged ? "Trip computer" : g_panel.page == 2 ? "Vehicle" : "Trip";
        panel_text_at(title, R, PANEL_PAD_Y, 0);
        if (avg[0])
            panel_text_at(avg, L, PANEL_PAD_Y, 2);
        const int x0 = R + panel_width(title) + 10, y = PANEL_PAD_Y + PANEL_FONT_ASCENT - 7;
        int x1 = avg[0] ? L - panel_width(avg) - 10 : L;
        if (paged && g_panel.pages == 2 && !avg[0]) {   /* the page dots, right-aligned, centred on the rule */
            panel_dot(L - 4 - 16, y + 1, 4, g_panel.page == 2 ? 50 : 100);
            panel_dot(L - 4, y + 1, 4, g_panel.page == 2 ? 100 : 50);
            x1 = L - 24 - 10;
        }
        for (int row = y; row < y + 2; ++row)
            for (int col = x0; col < x1; ++col)
                g_panel.draw[row * g_panel.w + col] = (uint8_t)(PANEL_BG + (PANEL_FG - PANEL_BG) * 6 / 10);
    }
    const int top[4] = {PANEL_PAD_Y + PANEL_LINE, PANEL_PAD_Y + 2 * PANEL_LINE, PANEL_PAD_Y + 3 * PANEL_LINE,
                        PANEL_PAD_Y + 4 * PANEL_LINE};
    /* 1: trip start, duration, distance (cluster) */
    if (strstr(kombi, "start=") && sscanf(strstr(kombi, "start=") + 6, "%d:%d", &v, &w) == 2 && v >= 0)
        snprintf(a, sizeof(a), I_CLOCK "%d:%02d", v, w);
    else
        strcpy(a, I_CLOCK "--:--");
    int hours = 0, minutes;
    kombi_value(kombi, "hours", &hours);
    if (kombi_value(kombi, "minutes", &minutes) && hours > 0)
        snprintf(b, sizeof(b), I_STOPWATCH "%d:%02d h", hours, minutes);
    else if (kombi_value(kombi, "minutes", &minutes))
        snprintf(b, sizeof(b), I_STOPWATCH "%d min", minutes);
    else
        strcpy(b, I_STOPWATCH "-- min");
    if (kombi_value(kombi, "km", &v))
        snprintf(c, sizeof(c), I_ROAD "%d km", v);
    else
        strcpy(c, I_ROAD "-- km");
    if (paged) {
        strcpy(pg[0], a);
        strcpy(pg[1], b);
        strcpy(pg[2], c);
    } else {
        panel_text_at(a, R, top[0], 0);
        panel_text_at(b, M, top[0], 1);
        panel_text_at(c, L, top[0], 2);
    }
    /* 2: average consumption and speed (cluster, x0.1; CDS averageConsumption2 / averageSpeed2 otherwise) */
    if (kombi_value(kombi, "cons", &v) && v < 4095)
        snprintf(a, sizeof(a), I_PUMP "%d.%d L/100km", v / 10, v % 10);
    else if (cds_value(cds, "driving.averageConsumption", "averageConsumption2", &x))
        snprintf(a, sizeof(a), I_PUMP "%.1f L/100km", x);
    else
        strcpy(a, I_PUMP "-- L/100km");
    if (kombi_value(kombi, "speed", &v) && v < 4095)
        snprintf(b, sizeof(b), I_GAUGE "%d.%d km/h", v / 10, v % 10);
    else if (cds_value(cds, "driving.averageSpeed", "averageSpeed2", &x))
        snprintf(b, sizeof(b), I_GAUGE "%.1f km/h", x);
    else
        strcpy(b, I_GAUGE "-- km/h");
    if (paged) {
        strcpy(pg[3], a);
        strcpy(pg[4], b);
    } else {
        panel_text_at(a, R, top[1], 0);
        panel_text_at(b, L, top[1], 2);
    }
    /* 3: range, tank, instantaneous consumption. CDS engine.consumption is a counter, not a rate (car: it
     * rises with the engine idling and wraps at 65536). Its unit is a guess: microlitres of fuel per count
     * (decoder.fuelscale: microlitres per count x 1000, default 1000), so L/h = counts per second x 0.0036. The rate is
     * taken over the last 5 s (one sample a second, each step unwrapped on its own); from 5 km/h on
     * (driving.speedActual) it is shown as L/100km. */
    if (cds_value(cds, "sensors.fuel", "range", &x))
        snprintf(a, sizeof(a), I_RANGE "%.0f km", x);
    else
        strcpy(a, I_RANGE "-- km");
    if (cds_value(cds, "sensors.fuel", "tanklevel", &x))
        snprintf(b, sizeof(b), I_CAN "%.0f L", x);
    else
        strcpy(b, I_CAN "-- L");
    {
        enum { SAMPLES = 6 };
        static long long when[SAMPLES];
        static long count[SAMPLES];
        static int n;
        static long scale = -1;
        if (scale < 0)
            scale = read_number(RT_DIR "/decoder.fuelscale", 1000);
        strcpy(c, I_DROP "-- L/h");
        if (cds_value(cds, "engine.consumption", "consumption", &x)) {
            if (n == SAMPLES) {
                memmove(when, when + 1, sizeof(when[0]) * (SAMPLES - 1));
                memmove(count, count + 1, sizeof(count[0]) * (SAMPLES - 1));
                --n;
            }
            when[n] = now_ms();
            count[n] = (long)x;
            ++n;
            long counts = 0;
            for (int i = 1; i < n; ++i)
                counts += (count[i] - count[i - 1]) & 0xffff;
            const double secs = n > 1 ? (when[n - 1] - when[0]) / 1000.0 : 0;
            if (secs >= 2.0) {
                const double lph = counts / secs * 0.0036 * scale / 1000.0;
                double speed = 0;
                if (cds_value(cds, "driving.speedActual", "speedActual", &speed) && speed >= 5)
                    snprintf(c, sizeof(c), lph / speed >= 0.9995 ? I_DROP "%.0f L/100km" : I_DROP "%.1f L/100km",
                             lph / speed * 100.0);   /* 100 and more (pulling away) without the decimal: fits */
                else
                    snprintf(c, sizeof(c), I_DROP "%.1f L/h", lph);
            }
        }
    }
    if (paged) {
        strcpy(pg[5], a);
        strcpy(pg[6], b);
        strcpy(pg[7], c);
    } else {
        /* "833 km  52 L  8.8 L/100km" does not fit at 380 px: the instantaneous consumption reads "L/100" then */
        if (R + panel_width(a) + 16 + panel_width(b) + 12 > L - panel_width(c)) {
            char* km = strstr(c, "L/100km");
            if (km)
                km[5] = 0;
        }
        panel_text_at(a, R, top[2], 0);
        panel_text_at(b, R + panel_width(a) + 16, top[2], 0);   /* tank right after range */
        panel_text_at(c, L, top[2], 2);
    }
    /* 4: outside, coolant, oil temperature, starter battery charge (CDS sensors.battery {"battery":N}, percent as
     * BimmerGestalt's apps read it, "ACC battery"; 255 = not known). Four items spread evenly over the line. */
    char d[40];
    double out_value = 0;
    const int have_out_value = cds_value(cds, "sensors.temperatureExterior", "temperatureExterior", &out_value);
    x = out_value;
    if (have_out_value)
        snprintf(a, sizeof(a), I_THERMO "%.1f\xb0" "C", x);
    else
        strcpy(a, I_THERMO "--\xb0" "C");
    if (cds_value(cds, "engine.temperature", "engine", &x))
        snprintf(b, sizeof(b), I_COOLANT "%.0f\xb0", x);
    else
        strcpy(b, I_COOLANT "--\xb0");
    if (cds_value(cds, "engine.temperature", "oil", &x))
        snprintf(c, sizeof(c), I_OIL "%.0f\xb0", x);
    else
        strcpy(c, I_OIL "--\xb0");
    if (cds_value(cds, "sensors.battery", "battery", &x) && x >= 0 && x < 255)
        snprintf(d, sizeof(d), I_BATTERY "%.0f%%", x);
    else
        strcpy(d, I_BATTERY "--%");
    if (paged) {
        strcpy(pg[8], a);
        strcpy(pg[9], b);
        strcpy(pg[10], c);
        strcpy(pg[11], d);
        panel_pages(pg, top, L, R);
        g_panel.have = 1;
        return;
    }
    const char* items[4] = {a, b, c, d};
    int total = 0;
    for (int i = 0; i < 4; ++i)
        total += panel_width(items[i]);
    if (L - R - total < 3 * 6 && have_out_value) {   /* hot engine and cold outside at 380 px: "-12°C" */
        snprintf(a, sizeof(a), I_THERMO "%.0f\xb0" "C", out_value);
        total = 0;
        for (int i = 0; i < 4; ++i)
            total += panel_width(items[i]);
    }
    {
        const int gap = (L - R - total) / 3;
        int xpos = R;
        for (int i = 0; i < 4; ++i) {
            panel_text_at(items[i], i == 3 ? L : xpos, top[3], i == 3 ? 2 : 0);
            xpos += panel_width(items[i]) + (gap > 4 ? gap : 4);
        }
    }
    g_panel.have = 1;
}

/* coverage of the box with rounded corners (PANEL_RADIUS), and of the same shape 1 px inside it: the difference is
 * the 1 px outline; 4 x 4 samples per pixel */
uint8_t g_corner[PANEL_W * PANEL_H_MAX], g_inner[PANEL_W * PANEL_H_MAX];

static int shape_samples(int col, int row, double inset)
{
    int in = 0;
    const double r = PANEL_RADIUS - inset;
    for (int sy = 0; sy < 4; ++sy)
        for (int sx = 0; sx < 4; ++sx) {
            const double x = col + (sx + 0.5) / 4, y = row + (sy + 0.5) / 4;
            const int W = g_panel.w, H = g_panel.h;
            if (x < inset || y < inset || x > W - inset || y > H - inset)
                continue;
            const double cx = x < PANEL_RADIUS ? PANEL_RADIUS : x > W - PANEL_RADIUS ? W - PANEL_RADIUS : x;
            const double cy = y < PANEL_RADIUS ? PANEL_RADIUS : y > H - PANEL_RADIUS ? H - PANEL_RADIUS : y;
            in += (x - cx) * (x - cx) + (y - cy) * (y - cy) <= r * r;
        }
    return in;
}

void corner_mask(void)
{
    for (int row = 0; row < g_panel.h; ++row)
        for (int col = 0; col < g_panel.w; ++col) {
            g_corner[row * g_panel.w + col] = (uint8_t)(shape_samples(col, row, 0) * 255 / 16);
            g_inner[row * g_panel.w + col] = (uint8_t)(shape_samples(col, row, 1) * 255 / 16);
        }
}

/* background colour and opacity: decoder.panelbg, hex RRGGBBAA (to match the phone picture's dark grey
 * buttons; default 000000B4, translucent black; the car: 323232F0). Read when a stream is set up. Text colour and
 * outline follow from it (sub_box). Grey backgrounds are exact; for coloured ones red and blue may come out swapped
 * (the order of the library's colour table in the surface is not traced). */
unsigned g_bg_r = 0, g_bg_g = 0, g_bg_b = 0, g_bg_a = 0xB4;

/* the volume bar's colours: near-black and white, the same with red and blue swapped */
const unsigned char g_vol_rgb[6][3] = {
    {16, 18, 22},     /* VOL_DARK: obsidian glass pill (also notice bg) */
    {96, 102, 112},   /* VOL_LIGHT: crisp 1 px pill outline + muted text */
    {170, 178, 188},  /* VOL_EDGE: mid-tone anti-alias */
    {42, 48, 56},     /* VOL_TRACK: slim rounded empty track */
    {245, 247, 250},  /* VOL_CREAM: crisp CarPlay white bar fill */
    {255, 255, 255},  /* VOL_PALE: pure white icon, highlight & % text */
};

struct g_sub_t g_sub;

struct g_vol_t g_vol = {-1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};

struct g_fps_t g_fps = {0, -1, 0, 0, 0, 0};

/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Valentin Radu */
// AirPlay receiver: /info: displays, audio formats, input devices, the icon
#include "airplay_internal.h"

/* ---- /info ---- */

static struct bp* hid_device(unsigned uid, const char* name, const unsigned char* descriptor, unsigned n)
{
    struct bp* d = bp_dict();
    char id[16];
    snprintf(id, sizeof(id), "%x", uid);
    bp_set(d, "hidProductID", bp_int(1));
    bp_set(d, "hidVendorID", bp_int(2));
    bp_set(d, "hidCountryCode", bp_int(0));
    bp_set(d, "uuid", bp_str(id));
    bp_set(d, "name", bp_str(name));
    bp_set(d, "displayUUID", bp_str(MAIN_UUID));
    bp_set(d, "hidDescriptor", bp_data(descriptor, n));
    return d;
}

/* HID report descriptors as xcertplay's (AirPlayHid.kt): knob {buttons select / home / back, x, y, wheel}; media
 * (one byte: 1 play, 2 pause, 3 play/pause, 4 next, 5 previous, 6 ...); telephony (one byte) */
static const unsigned char KNOB_DESCRIPTOR[] = {
    0x05, 0x01, 0x09, 0x08, 0xa1, 0x01, 0x05, 0x09, 0x09, 0x01, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x01, 0x81,
    0x02, 0x05, 0x0c, 0x0a, 0x23, 0x02, 0x0a, 0x24, 0x02, 0x95, 0x02, 0x81, 0x02, 0x95, 0x05, 0x81, 0x01, 0x05, 0x01,
    0x09, 0x01, 0xa1, 0x00, 0x09, 0x30, 0x09, 0x31, 0x15, 0x81, 0x25, 0x7f, 0x75, 0x08, 0x95, 0x02, 0x81, 0x02, 0xc0,
    0x09, 0x38, 0x15, 0x81, 0x25, 0x7f, 0x75, 0x08, 0x95, 0x01, 0x81, 0x06, 0xc0};

static const unsigned char MEDIA_DESCRIPTOR[] = {
    0x05, 0x0c, 0x09, 0x01, 0xa1, 0x01, 0x15, 0x00, 0x25, 0x06, 0x05, 0x0c, 0x0a, 0x00, 0x00, 0x0a, 0xb0, 0x00, 0x0a,
    0xb1, 0x00, 0x0a, 0xcd, 0x00, 0x0a, 0xb5, 0x00, 0x0a, 0xb6, 0x00, 0x0a, 0x9e, 0x02, 0x75, 0x08, 0x95, 0x01, 0x81,
    0x00, 0xc0};

static const unsigned char PHONE_DESCRIPTOR[] = {
    0x05, 0x0b, 0x09, 0x07, 0xa1, 0x01, 0x15, 0x00, 0x25, 0x11, 0x05, 0x0b, 0x09, 0x00, 0x09, 0x20, 0x09, 0x21,
    0x09, 0x26, 0x09, 0x2f, 0x09, 0xb0, 0x09, 0xb1, 0x09, 0xb2, 0x09, 0xb3, 0x09, 0xb4, 0x09, 0xb5, 0x09, 0xb6,
    0x09, 0xb7, 0x09, 0xb8, 0x09, 0xb9, 0x09, 0xba, 0x09, 0xbb, 0x05, 0x07, 0x09, 0x2a, 0x75, 0x08, 0x95, 0x01,
    0x81, 0x00, 0xc0};

static struct bp* resource(int id)
{
    struct bp* r = bp_dict();
    bp_set(r, "resourceID", bp_int(id));
    bp_set(r, "transferType", bp_int(1));
    bp_set(r, "transferPriority", bp_int(100));
    bp_set(r, "takeConstraint", bp_int(100));
    bp_set(r, "borrowConstraint", bp_int(100));
    bp_set(r, "unborrowConstraint", bp_int(100));
    return r;
}

static struct bp* app_state(int id, const char* key, long long v, int boolean)
{
    struct bp* a = bp_dict();
    bp_set(a, "appStateID", bp_int(id));
    bp_set(a, key, boolean ? bp_bool((int)v) : bp_int(v));
    return a;
}

static void latency(struct bp* list, int type, const char* audio_type)
{
    struct bp* e = bp_add(list, bp_dict());
    bp_set(e, "type", bp_int(type));
    if (audio_type)
        bp_set(e, "audioType", bp_str(audio_type));
    bp_set(e, "inputLatencyMicros", bp_int(0));
    bp_set(e, "outputLatencyMicros", bp_int(0));
}

static void format(struct bp* list, int type, const char* audio_type, unsigned long long out, unsigned long long in)
{
    struct bp* e = bp_add(list, bp_dict());
    bp_set(e, "type", bp_int(type));
    bp_set(e, "audioType", bp_str(audio_type));
    bp_set(e, "audioOutputFormats", bp_uint(out));
    if (in)
        bp_set(e, "audioInputFormats", bp_uint(in));
}

/* Wired media formats. The main output on input_multich_0 (f3) plays 16-bit 44.1 kHz, and with both rates
 * offered the iPhone sent music at 44.1 kHz mostly, but at times at 48 kHz (a user's log: media switched
 * to 48000 Hz in the middle of a drive), which then had to be converted. With 44.1 kHz only, the iPhone's music reaches
 * the amplifier bit for bit (cp_audio.c). Another media output (stereo, 48 kHz): both rates, as before. The package
 * file carplay.media-48k offers both again. Not car-tested. */
static unsigned long long media_formats(void)
{
    if (!g_opt.media_out || !strstr(g_opt.media_out, "multich") || access(OEM_DIR "carplay.media-48k", F_OK) == 0)
        return F_MEDIA;
    return F_MEDIA_44K;
}

static unsigned png_crc(const unsigned char* p, unsigned n, unsigned c)
{
    static unsigned t[256];
    static int made;
    unsigned i, k;
    if (!made) {
        for (i = 0; i < 256; ++i) {
            unsigned v = i;
            for (k = 0; k < 8; ++k)
                v = v & 1 ? 0xedb88320u ^ (v >> 1) : v >> 1;
            t[i] = v;
        }
        made = 1;
    }
    for (i = 0; i < n; ++i)
        c = t[(c ^ p[i]) & 0xff] ^ (c >> 8);
    return c;
}

static unsigned png_chunk(unsigned char* o, unsigned at, const char* type, const unsigned char* d, unsigned n)
{
    put32(o + at, n);
    memcpy(o + at + 4, type, 4);
    if (n)
        memcpy(o + at + 8, d, n);
    put32(o + at + 8 + n, png_crc(o + at + 4, n + 4, 0xffffffffu) ^ 0xffffffffu);
    return at + 12 + n;
}

/* a square RGBA picture (size x size, rows of 4 * size bytes) as a PNG, the image data as one stored deflate block
 * (size <= 120: under 64 KB) */
static unsigned char* png_rgba(unsigned size, const unsigned char* rgba, unsigned* out_n)
{
    const unsigned row = 1 + 4 * size, raw_n = row * size;
    unsigned char* raw = (unsigned char*)calloc(1, raw_n);
    unsigned char* z = (unsigned char*)malloc(raw_n + 11);
    unsigned char* o = (unsigned char*)malloc(raw_n + 128);
    unsigned char ihdr[13];
    unsigned y, a = 1, b = 0, i, at;
    if (!raw || !z || !o || raw_n > 65535) {
        free(raw);
        free(z);
        free(o);
        return 0;
    }
    for (y = 0; y < size; ++y)   /* filter byte 0, then the row */
        memcpy(raw + y * row + 1, rgba + y * 4 * size, 4 * size);
    z[0] = 0x78;
    z[1] = 0x01;
    z[2] = 1;   /* the final block, stored */
    z[3] = (unsigned char)raw_n;
    z[4] = (unsigned char)(raw_n >> 8);
    z[5] = (unsigned char)~raw_n;
    z[6] = (unsigned char)(~raw_n >> 8);
    memcpy(z + 7, raw, raw_n);
    for (i = 0; i < raw_n; ++i) {
        a = (a + raw[i]) % 65521;
        b = (b + a) % 65521;
    }
    put32(z + 7 + raw_n, (b << 16) | a);
    memcpy(o, "\x89PNG\r\n\x1a\n", 8);
    put32(ihdr, size);
    put32(ihdr + 4, size);
    ihdr[8] = 8;
    ihdr[9] = 6;
    ihdr[10] = ihdr[11] = ihdr[12] = 0;
    at = png_chunk(o, 8, "IHDR", ihdr, 13);
    at = png_chunk(o, at, "IDAT", z, raw_n + 11);
    at = png_chunk(o, at, "IEND", 0, 0);
    free(raw);
    free(z);
    *out_n = at;
    return o;
}

/* a plain round icon */
static unsigned char* oem_icon_drawn(unsigned size, unsigned* out_n)
{
    unsigned char* px = (unsigned char*)malloc(4 * size * size);
    unsigned char* png;
    unsigned x, y;
    const double c = (size - 1) / 2.0, r = size / 2.0 - 1;
    if (!px)
        return 0;
    for (y = 0; y < size; ++y)
        for (x = 0; x < size; ++x) {
            unsigned char* p = px + 4 * (y * size + x);
            const double d = sqrt((x - c) * (x - c) + (y - c) * (y - c));
            double cover = r + 0.5 - d;   /* antialiased edge */
            const int ring = d > r - 5;
            cover = cover < 0 ? 0 : cover > 1 ? 1 : cover;
            p[0] = p[1] = p[2] = (unsigned char)(ring ? 200 : 32);
            p[3] = (unsigned char)(255 * cover);
        }
    png = png_rgba(size, px, out_n);
    free(px);
    return png;
}

/* The car's own logo: the NBT keeps the logo it shows on an iPod in /opt/mm/data/ipodlogo (seen in the car):
 * [width u16][height u16][row bytes u32], little endian, then RGB565 (little endian) rows; bmw_310_168.logo holds a
 * 206 x 168 picture, the round logo on a light grey ground. Its round logo is found by its dark outer ring (the
 * bounding box of the dark pixels), cut out as a circle (outside it transparent, the edge smoothed) and scaled to
 * size x size, 4 x 4 samples per pixel. 0 when there is no such file or no dark ring in it. */
static unsigned char* oem_icon_car(unsigned size, unsigned* out_n)
{
    static const char* const files[] = {"/fs/sda0/opt/mm/data/ipodlogo/bmw_310_168.logo",
                                        "/fs/sda0/opt/mm/data/ipodlogo/bmw_166_76.logo"};
    unsigned char* f = (unsigned char*)malloc(160 * 1024);
    unsigned char *px = 0, *png = 0;
    unsigned k, w = 0, h = 0, stride = 0, x, y;
    int n = -1, x0 = 1 << 30, y0 = 1 << 30, x1 = -1, y1 = -1;
    if (!f)
        return 0;
    for (k = 0; k < sizeof(files) / sizeof(files[0]); ++k) {
        n = file_read(files[k], f, 160 * 1024);
        if (n < 8)
            continue;
        w = get16le(f);
        h = get16le(f + 2);
        stride = get32le(f + 4);
        if (w >= 32 && h >= 32 && w <= 1024 && stride >= 2 * w && (unsigned)n >= 8 + stride * h)
            break;
        n = -1;
    }
    if (n < 0) {
        free(f);
        return 0;
    }
#define LOGO_PX(xx, yy) get16le(f + 8 + (yy) * stride + 2 * (xx))
    for (y = 0; y < h; ++y)   /* the dark outer ring's bounding box */
        for (x = 0; x < w; ++x) {
            const unsigned v = LOGO_PX(x, y);
            const unsigned luma = ((v >> 11) * 8 * 3 + ((v >> 5) & 63) * 4 * 6 + (v & 31) * 8) / 10;
            if (luma < 48) {
                if ((int)x < x0)
                    x0 = (int)x;
                if ((int)x > x1)
                    x1 = (int)x;
                if ((int)y < y0)
                    y0 = (int)y;
                if ((int)y > y1)
                    y1 = (int)y;
            }
        }
    if (x1 - x0 < 24 || y1 - y0 < 24 || !(px = (unsigned char*)malloc(4 * size * size))) {
        say("airplay: the car's logo %s: no round logo found in it", files[k]);
        free(f);
        return 0;
    }
    {
        const double cx = (x0 + x1 + 1) / 2.0, cy = (y0 + y1 + 1) / 2.0;
        const double r = ((x1 - x0 + 1) > (y1 - y0 + 1) ? (x1 - x0 + 1) : (y1 - y0 + 1)) / 2.0;
        const double scale = 2 * r / size;   /* source pixels per icon pixel */
        for (y = 0; y < size; ++y)
            for (x = 0; x < size; ++x) {
                unsigned sr = 0, sg = 0, sb = 0, in = 0, i, j;
                unsigned char* p = px + 4 * (y * size + x);
                for (j = 0; j < 4; ++j)
                    for (i = 0; i < 4; ++i) {
                        const double sx = cx - r + (x + (i + 0.5) / 4) * scale;
                        const double sy = cy - r + (y + (j + 0.5) / 4) * scale;
                        int ix = (int)sx, iy = (int)sy;
                        unsigned v;
                        if ((sx - cx) * (sx - cx) + (sy - cy) * (sy - cy) > r * r)
                            continue;   /* outside the circle: transparent */
                        ix = ix < 0 ? 0 : ix >= (int)w ? (int)w - 1 : ix;
                        iy = iy < 0 ? 0 : iy >= (int)h ? (int)h - 1 : iy;
                        v = LOGO_PX(ix, iy);
                        sr += (v >> 11) * 255 / 31;
                        sg += ((v >> 5) & 63) * 255 / 63;
                        sb += (v & 31) * 255 / 31;
                        ++in;
                    }
                p[0] = (unsigned char)(in ? sr / in : 0);
                p[1] = (unsigned char)(in ? sg / in : 0);
                p[2] = (unsigned char)(in ? sb / in : 0);
                p[3] = (unsigned char)(in * 255 / 16);
            }
        say("airplay: the car's logo from %s (%ux%u, its circle %.0f px across at %.0f,%.0f) as a %ux%u icon",
            files[k], w, h, 2 * r, cx, cy, size, size);
    }
#undef LOGO_PX
    png = png_rgba(size, px, out_n);
    free(px);
    free(f);
    return png;
}

static void oem_icon(struct bp* d)
{
    static unsigned char* png;
    static unsigned png_n, w, h;
    char label[64] = "BMW";
    struct bp *icons, *icon;
    int n = file_read(OEM_DIR "carplay.oem-label", label, sizeof(label) - 1);
    if (n > 0) {
        label[n] = 0;
        label[strcspn(label, "\r\n")] = 0;
        if (!label[0])
            strcpy(label, "BMW");
    } else
        strcpy(label, "BMW");
    if (!png) {
        unsigned char* f = (unsigned char*)malloc(200 * 1024);
        n = f ? file_read(OEM_DIR "carplay.oem-icon.png", f, 200 * 1024) : -1;
        if (n > 24 && !memcmp(f, "\x89PNG", 4) && !memcmp(f + 12, "IHDR", 4) && get32(f + 16) >= 16 &&
            get32(f + 16) <= 192 && get32(f + 20) >= 16 && get32(f + 20) <= 192) {
            png = f;
            png_n = (unsigned)n;
            w = get32(f + 16);
            h = get32(f + 20);
            say("airplay: /info the car's icon from carplay.oem-icon.png (%ux%u, %u bytes)", w, h, png_n);
        } else {
            if (n > 0)
                say("airplay: carplay.oem-icon.png is no PNG of 16..192 px: the car's logo instead");
            free(f);
            png = oem_icon_car(120, &png_n);
            if (!png)
                png = oem_icon_drawn(120, &png_n);
            w = h = 120;
        }
    }
    if (!png)
        return;
    bp_set(d, "oemIconVisible", bp_bool(1));
    bp_set(d, "oemIconLabel", bp_str(label));
    icons = bp_set(d, "oemIcons", bp_array());
    icon = bp_add(icons, bp_dict());
    bp_set(icon, "imageData", bp_data(png, png_n));
    bp_set(icon, "widthPixels", bp_int(w));
    bp_set(icon, "heightPixels", bp_int(h));
    bp_set(icon, "prerendered", bp_bool(1));
    say("airplay: /info the car's icon \"%s\"", label);
}

struct bp* info_plist(void)
{
    struct bp* d = bp_dict();
    struct bp *modes, *list, *disp, *area, *safe;
    const unsigned long long mic = !g_opt.mic ? 0 : F_MIC;
    const unsigned long long assistant = F_ASSISTANT, navigation = F_NAVIGATION;
    /* "Maintain Bluetooth" unticked: telephony and its microphone only at the car's NAD rate, 8 kHz mono (16 kHz
     * with nad-16k), so the voice needs no resampling on its way to and from natp (not car-tested; as the
     * knowledge base shared with us). Ticked: 8 / 16 / 24 kHz as before. */
    const int nad = tel_mode();
    const unsigned long long nad_fmt = tel_nad_rate() == 16000 ? F_16K_MONO : F_8K_MONO;
    const unsigned long long phone = nad ? nad_fmt : F_PHONE;
    const unsigned long long phone_mic = !g_opt.mic ? 0 : nad ? nad_fmt : mic;
    bp_set(d, "sourceVersion", bp_str(SOURCE_VERSION));
    bp_set(d, "features", bp_uint(FEATURES));
    bp_set(d, "statusFlags", bp_int(4));
    bp_set(d, "model", bp_str("NBT"));
    bp_set(d, "manufacturer", bp_str("BMW"));
    bp_set(d, "deviceID", bp_str(DEVICE_ID));
    list = bp_set(d, "bluetoothIDs", bp_array());
    bp_add(list, bp_str(BT_ID));
    {   /* "Maintain Bluetooth" unticked: the car's own Bluetooth address too (nbt_knob reads it from 204C into
         * /fs/ram3/nbt-bt-own-addr), after ours, so the iPhone takes the car's Bluetooth for this CarPlay car and
         * leaves it while CarPlay runs, as with a car that has CarPlay built in (car: the iPhone stayed
         * connected to it). CAR-INPUT(bt-own-id): whether the iPhone then
         * leaves it. The package file
         * carplay.no-car-btid leaves it out. 2026-12-03, not car-tested. */
        char own[24];
        const int use = tel_mode() && access(NBT_SET_CARPLAY_NO_CAR_BTID, F_OK) != 0;
        int n = use ? file_read(NBT_RAM_BT_OWN_ADDR, own, sizeof(own) - 1) : 0;
        if (use && n < 17)   /* not read yet this boot (car: /info can come first): the one kept before */
            n = file_read(NBT_SET_BT_OWN_ADDR, own, sizeof(own) - 1);
        if (n >= 17) {
            own[17] = 0;
            if (strcmp(own, BT_ID)) {
                bp_add(list, bp_str(own));
                say("airplay: /info bluetoothIDs: %s and the car's own %s (Maintain Bluetooth off)", BT_ID, own);
            }
        } else if (tel_mode())
            say("airplay: /info bluetoothIDs: %s only (the car's own address not read yet)", BT_ID);
    }
    bp_set(d, "name", bp_str("BMW NBT"));
    bp_set(d, "rightHandDrive", bp_bool(g_opt.right_hand_drive));   /* the dock on the driver's side */
    bp_set(d, "keepAliveLowPower", bp_bool(0));
    bp_set(d, "keepAliveSendStatsAsBody", bp_bool(0));
    modes = bp_set(d, "modes", bp_dict());
    list = bp_set(modes, "resources", bp_array());
    bp_add(list, resource(1));
    bp_add(list, resource(2));
    list = bp_set(modes, "appStates", bp_array());
    bp_add(list, app_state(2, "state", 0, 1));
    bp_add(list, app_state(1, "speechMode", -1, 0));
    bp_add(list, app_state(3, "state", 0, 1));
    if (g_opt.audio) {
        list = bp_set(d, "audioLatencies", bp_array());
        latency(list, 100, 0);
        latency(list, 100, "default");
        latency(list, 100, "media");
        latency(list, 100, "telephony");
        latency(list, 100, "speechRecognition");
        latency(list, 100, "alert");
        latency(list, 101, 0);
        latency(list, 101, "default");
        list = bp_set(d, "audioFormats", bp_array());
        format(list, 100, "compatibility", assistant, mic);
        format(list, 101, "compatibility", navigation, 0);
        format(list, 100, "default", assistant, mic);
        format(list, 100, "alert", navigation, 0);
        format(list, 100, "media", media_formats(), 0);
        say("airplay: /info media LPCM %s", media_formats() == F_MEDIA_44K ? "44.1 kHz only (bit for bit to the car)" :
            "44.1 / 48 kHz");
        format(list, 100, "telephony", phone, phone_mic);
        format(list, 100, "speechRecognition", assistant, mic);
        format(list, 101, "default", navigation, 0);
    }
    list = bp_set(d, "extendedFeatures", bp_array());
    bp_add(list, bp_str("vocoderInfo"));
    bp_add(list, bp_str("enhancedRequestCarUI"));
    list = bp_set(d, "displays", bp_array());
    disp = bp_add(list, bp_dict());
    bp_set(disp, "uuid", bp_str(MAIN_UUID));
    bp_set(disp, "type", bp_int(110));
    bp_set(disp, "maxFPS", bp_int(g_opt.fps));
    bp_set(disp, "widthPixels", bp_int(g_opt.width));
    bp_set(disp, "heightPixels", bp_int(g_opt.height));
    bp_set(disp, "widthPixelsMax", bp_int(g_opt.width));
    bp_set(disp, "heightPixelsMax", bp_int(g_opt.height));
    bp_set(disp, "widthPhysical", bp_int(g_opt.width_mm));
    bp_set(disp, "heightPhysical", bp_int(g_opt.height_mm));
    /* features: knobs (0x02), no touch; primary input: the knob (3; 1 = touch screen, 2 = touch pad: a guess from
     * Apple's AirPlay constants, xcertplay only uses 1) */
    bp_set(disp, "features", bp_int(0x02));
    bp_set(disp, "primaryInputDevice", bp_int(3));
    /* the initial UI and map appearance: automatic (0), so the iPhone follows setNightMode (see airplay_night_poll);
     * the keys ChairPlay (GPL-3.0, upstream docs/TANG21_APPEARANCE.md: car-tested there, CarPlay followed the head
     * unit's light / dark only once these were declared) sends, written here again */
    bp_set(disp, "uiAppearanceMode", bp_int(0));
    bp_set(disp, "uiAppearanceSetting", bp_int(0));
    bp_set(disp, "mapAppearanceMode", bp_int(0));
    bp_set(disp, "mapAppearanceSetting", bp_int(0));
    list = bp_set(disp, "viewAreas", bp_array());
    area = bp_add(list, bp_dict());
    {
        const int vh = g_opt.view_height > 0 && g_opt.view_height <= g_opt.height ? g_opt.view_height : g_opt.height;
        bp_set(area, "viewAreaIndex", bp_int(0));
        bp_set(area, "widthPixels", bp_int(g_opt.width));
        bp_set(area, "heightPixels", bp_int(vh));
        bp_set(area, "originXPixels", bp_int(0));
        bp_set(area, "originYPixels", bp_int(0));
        bp_set(area, "viewAreaTransitionControl", bp_int(0));
        bp_set(area, "viewAreaStatusBarEdge", bp_int(0));
        bp_set(area, "viewAreaSupportsFocusTransfer", bp_bool(0));
        if (g_opt.rounded) {   /* rounded corners: safe area over the visible view area */
            safe = bp_set(area, "safeArea", bp_dict());
            bp_set(safe, "widthPixels", bp_int(g_opt.width));
            bp_set(safe, "heightPixels", bp_int(vh));
            bp_set(safe, "originXPixels", bp_int(0));
            bp_set(safe, "originYPixels", bp_int(0));
            /* drawUIOutsideSafeArea=0 when the view area is shorter than the stream canvas (1280x480 inside 1280x720)
             * so all four corners round cleanly to black without wallpaper bleeding behind the dock */
            bp_set(safe, "drawUIOutsideSafeArea", bp_bool(vh == g_opt.height ? 1 : 0));
        }
    }
    bp_set(disp, "initialViewArea", bp_int(0));
    bp_set(disp, "adjacentViewAreas", bp_array());
    if (!g_opt.rounded)   /* square corners: the screen masks its own (see above) */
        bp_set(disp, "cornerMasks", bp_bool(1));
    say("airplay: /info corners: %s", g_opt.rounded ? "rounded (Prefer rounded corners)" : "square (cornerMasks)");
    list = bp_set(d, "hidDevices", bp_array());
    bp_add(list, hid_device(HID_KNOB, "BMW iDrive Controller", KNOB_DESCRIPTOR, sizeof(KNOB_DESCRIPTOR)));
    bp_add(list, hid_device(HID_MEDIA, "BMW Media Keys", MEDIA_DESCRIPTOR, sizeof(MEDIA_DESCRIPTOR)));
    bp_add(list, hid_device(HID_PHONE, "BMW Telephony", PHONE_DESCRIPTOR, sizeof(PHONE_DESCRIPTOR)));
    oem_icon(d);
    return d;
}

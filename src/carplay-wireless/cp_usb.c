/* nbt_carplay: the iPhone on the car's USB port (QNX usbdi), as nbt_carplay_probe found it on the car (2026-11-23).
 * SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Valentin Radu
 *
 * 1. wait for an Apple device; attach to one of its interfaces (the stock iPod stack may hold others)
 * 2. if no configuration has both the USB multiplexor (ff/fe/02) and CDC NCM (02/0d): vendor request 0x52 (IN, value
 *    0, index 4, 1 byte); the iPhone re-connects with more configurations (iPhone 15 Pro Max: 6; the 6th = PTP +
 *    Apple Mobile Device + Apple USB Ethernet + NCM)
 * 3. select that configuration. The USB stack reports its interfaces only to a new connection (the probe had to be
 *    run again): connect again at once, and again each second while they are not there (4 times)
 * 4. attach to the multiplexor's interface and open its pipes there (through another interface's attachment every
 *    transfer failed with ENOENT); attach to the first NCM function's data interface, select its alternate setting 1
 *    and open its bulk pipes; the MAC address: the NCM function's iMACAddress string
 * Transfers wait for their completion callback (usbd_io returns at once). An unplug is seen by the removal callback.
 *
 * The car's own iPod handlers: for every Apple device vdev-medialaunch starts "io-fs-media -dipod,transport=usb:
 * busno=B:devno=D..." and "io-audio -dipod busno=B,devno=D,..." (umass-enum.cfg, car 2026-11-24). With the iPhone
 * plugged in at boot they hold all three interfaces of its configuration 2 ("Resource busy"), so not even the CarPlay
 * request can go out; plugged in later, interface 2 stays free. When nothing can be attached, the two handlers of this
 * one device are ended (pidin arg, SIGTERM, then SIGKILL) and the attachment is tried again. After the CarPlay request
 * the iPhone re-connects and the launcher starts new handlers, which leave the multiplexor and NCM interfaces to us
 * (as on every run so far).
 *
 * Wireless (--wireless, docs/WIRELESS-BRIDGE.md): instead of an iPhone the bridge board's USB gadget 1d6b:0104, one
 * configuration with one NCM function and nothing else; its NCM function is opened the same way.
 */
#include <sys/usbdi.h>
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "cp.h"
#include "cp_clock.h"
#include "cp_usb.h"

#define APPLE 0x05ac
#define BRIDGE_VENDOR 0x1d6b   /* the board's gadget (Linux Foundation, multifunction composite gadget) */
#define BRIDGE_PRODUCT 0x0104

/* An iPhone that keeps re-connecting (reported in PR #5 of the project's GitHub repository, by wesleyredhat, with
 * the logs of a bench NBT, NBT_L15184A: it re-enumerated every ~2 s for as long as native_service kept starting
 * nbt_carplay): every insertion stays in g_inst, also of a device number that is already gone again. attach() took
 * such an instance's "No such device" like the iPod handlers' "Resource busy", usb_open() then ended the car's iPod
 * handlers (of g_inst[0], an old device number), which made the iPhone re-connect once more. So: removed instances are
 * marked and skipped, the first attach waits until the iPhone stopped re-connecting, and only a real "Resource busy"
 * (EBUSY, car 2026-11-23: the iPod handlers holding the interfaces) ends the handlers, those of the device that
 * answered it. Written for this project from that report (not car-tested). */
static pthread_mutex_t g_m = PTHREAD_MUTEX_INITIALIZER;
static usbd_device_instance_t g_inst[64];
static unsigned char g_removed[64];   /* g_inst[i] was removed again: never attached to */
static unsigned g_count;
static long long g_changed_ms;        /* CLOCK_MONOTONIC ms of the last insertion or removal */
static unsigned g_devno = 0xffff, g_path = 0xffff;
static volatile int g_gone;
static volatile int g_armed;   /* the iPhone is set up: from now on its removal is an unplug */
static int g_quiet;            /* attach failures not logged (while trying again) */
static int g_busy;             /* an attach was refused with EBUSY (another driver holds that interface) ... */
static usbd_device_instance_t g_busy_inst;   /* ... by this instance */

static long long mono_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (long long)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static void inserted(struct usbd_connection* c, usbd_device_instance_t* d)
{
    (void)c;
    pthread_mutex_lock(&g_m);
    if (g_count < sizeof(g_inst) / sizeof(g_inst[0])) {
        g_removed[g_count] = 0;
        g_inst[g_count++] = *d;
    }
    g_changed_ms = mono_ms();
    pthread_mutex_unlock(&g_m);
    say("usb: %04x:%04x device %u configuration %u interface %u", (unsigned)d->ident.vendor,
        (unsigned)d->ident.device, (unsigned)d->devno, (unsigned)d->config, (unsigned)d->iface);
}

static void removed(struct usbd_connection* c, usbd_device_instance_t* d)
{
    unsigned i, exact = 0;
    (void)c;
    /* this instance; if none matches it exactly (a removal for the whole device), every instance of its device number
     * known so far (instances inserted after this, of a new configuration, stay) */
    pthread_mutex_lock(&g_m);
    for (i = 0; i < g_count; ++i)
        if (g_inst[i].path == d->path && g_inst[i].devno == d->devno && g_inst[i].config == d->config &&
            g_inst[i].iface == d->iface) {
            g_removed[i] = 1;
            exact = 1;
        }
    if (!exact)
        for (i = 0; i < g_count; ++i)
            if (g_inst[i].path == d->path && g_inst[i].devno == d->devno)
                g_removed[i] = 1;
    g_changed_ms = mono_ms();
    pthread_mutex_unlock(&g_m);
    /* not while setting it up: after the CarPlay request and the configuration change it re-connects (car
     * 2026-11-23: that removal was taken as an unplug and everything stopped) */
    if (g_armed && d->devno == g_devno && d->path == g_path && !g_gone) {
        g_gone = 1;
        say("usb: the iPhone was unplugged");
    }
}

int usb_gone(void)
{
    return g_gone;
}

static unsigned count(void)
{
    unsigned n;
    pthread_mutex_lock(&g_m);
    n = g_count;
    pthread_mutex_unlock(&g_m);
    return n;
}

static int connect_stack(struct usb* u)
{
    usbd_connect_parm_t parm;
    static usbd_funcs_t funcs;
    static usbd_device_ident_t ident;
    int rc;
    memset(&parm, 0, sizeof(parm));
    memset(&funcs, 0, sizeof(funcs));
    ident.vendor = g_opt.wireless ? BRIDGE_VENDOR : APPLE;
    ident.device = ident.dclass = ident.subclass = ident.protocol = USBD_CONNECT_WILDCARD;
    if (g_opt.wireless)
        ident.device = BRIDGE_PRODUCT;
    funcs.nentries = _USBDI_NFUNCS;
    funcs.insertion = inserted;
    funcs.removal = removed;
    parm.vusb = USB_VERSION;
    parm.vusbd = USBD_VERSION;
    parm.ident = &ident;
    parm.funcs = &funcs;
    parm.connect_wait = 1;
    pthread_mutex_lock(&g_m);
    g_count = 0;
    g_changed_ms = mono_ms();
    pthread_mutex_unlock(&g_m);
    rc = usbd_connect(&parm, &u->conn);
    if (rc != EOK) {
        say("usb: connection to the USB stack failed: %s", strerror(rc));
        u->conn = 0;
        return -1;
    }
    return 0;
}

/* more than `after` instances within `seconds`, then 1 s for the rest */
static int wait_for(unsigned after, unsigned seconds)
{
    unsigned t;
    for (t = 0; t < seconds * 10 && !g_stop; ++t) {
        if (count() > after) {
            sleep(1);
            return 0;
        }
        usleep(100000);
    }
    return -1;
}

/* until no instance was inserted or removed for quiet_ms (at most max_s seconds): an iPhone still re-connecting is
 * not attached to in between */
static void settle(unsigned quiet_ms, unsigned max_s)
{
    unsigned t;
    for (t = 0; t < max_s * 10 && !g_stop; ++t) {
        long long changed;
        pthread_mutex_lock(&g_m);
        changed = g_changed_ms;
        pthread_mutex_unlock(&g_m);
        if (mono_ms() - changed >= quiet_ms)
            return;
        usleep(100000);
    }
    say("usb: the iPhone kept re-connecting for %u s", max_s);
}

/* the CarPlay configuration's multiplexor and both NCM interfaces all reported, within ms */
static int reported(const struct usb* u, unsigned ms)
{
    const long long end = mono_ms() + ms;
    for (;;) {
        unsigned i, have = 0;
        pthread_mutex_lock(&g_m);
        for (i = 0; i < g_count; ++i)
            if (!g_removed[i] && g_inst[i].config == u->cfg)
                have |= (g_inst[i].iface == u->mux_ifc) | (g_inst[i].iface == u->ncm_ctrl) << 1 |
                        (g_inst[i].iface == u->ncm_data) << 2;
        pthread_mutex_unlock(&g_m);
        if (have == 7)
            return 1;
        if (g_stop || mono_ms() >= end)
            return 0;
        usleep(20000);
    }
}

/* the first instance (from `first` on) matching cfg / ifc (any: ~0u) we can attach to; removed ones are skipped. An
 * EBUSY refusal is noted in g_busy / g_busy_inst. */
static struct usbd_device* attach(struct usb* u, unsigned first, unsigned cfg, unsigned ifc, usbd_device_instance_t* used)
{
    unsigned i;
    const unsigned n = count();
    for (i = first; i < n; ++i) {
        struct usbd_device* dev = 0;
        usbd_device_instance_t inst;
        int rc, removed_already;
        pthread_mutex_lock(&g_m);
        inst = g_inst[i];
        removed_already = g_removed[i];
        pthread_mutex_unlock(&g_m);
        if (removed_already || (cfg != ~0u && inst.config != cfg) || (ifc != ~0u && inst.iface != ifc))
            continue;
        rc = usbd_attach(u->conn, &inst, 0, &dev);
        if (rc == EOK) {
            if (used)
                *used = inst;
            g_devno = inst.devno;
            g_path = inst.path;
            return dev;
        }
        if (rc == EBUSY) {
            g_busy = 1;
            g_busy_inst = inst;
        }
        if (!g_quiet)
            say("usb: attach to configuration %u interface %u: %s", (unsigned)inst.config, (unsigned)inst.iface,
            strerror(rc));
    }
    return 0;
}

/* the number after "key" in s (0 if not there) */
static int number_after(const char* s, const char* key, unsigned* v)
{
    const char* p = strstr(s, key);
    return p && sscanf(p + strlen(key), "%u", v) == 1;
}

/* end the car's iPod handlers of this bus / device: number of processes ended */
static int end_ipod_handlers(unsigned bus, unsigned devno)
{
    FILE* f = popen("pidin arg", "r");
    char line[1024];
    pid_t pids[8];
    int n = 0, i, t;
    if (!f) {
        say("usb: pidin did not run");
        return 0;
    }
    while (fgets(line, sizeof(line), f) && n < 8) {
        unsigned pid, b, d;
        if (!strstr(line, "-dipod") || sscanf(line, "%u", &pid) != 1 || !number_after(line, "busno=", &b) ||
            !number_after(line, "devno=", &d) || b != bus || d != devno || (pid_t)pid == getpid())
            continue;
        line[strcspn(line, "\n")] = 0;
        say("usb: ending the car's iPod handler: %.160s", line);
        pids[n++] = (pid_t)pid;
        kill((pid_t)pid, SIGTERM);
    }
    pclose(f);
    /* up to 1 s, then SIGKILL. Car logs to 2026-12-14 (5 cars): io-fs-media never ended on SIGTERM (17 of 17, the
     * whole 3 s that were waited before); io-audio ended by itself within 0.82 s whenever it did */
    for (t = 0; t < 10 && n; ++t) {
        int alive = 0;
        for (i = 0; i < n; ++i)
            alive |= kill(pids[i], 0) == 0;
        if (!alive)
            break;
        usleep(100000);
    }
    for (i = 0; i < n; ++i)
        if (kill(pids[i], 0) == 0) {
            say("usb: process %d still there: SIGKILL", (int)pids[i]);
            kill(pids[i], SIGKILL);
        }
    return n;
}

static int carplay_request(struct usbd_device* dev)
{
    struct usbd_desc_node* node;
    usbd_descriptors_t* d = usbd_parse_descriptors(dev, 0, USB_DESC_DEVICE, 0, &node);
    struct usbd_pipe* pipe = 0;
    struct usbd_urb* urb = usbd_alloc_urb(0);
    unsigned char* buf = (unsigned char*)usbd_alloc(8);
    _Uint32t status = 0, actual = 0;
    int rc = -1;
    if (!d || !urb || !buf || usbd_open_pipe(dev, d, &pipe) != EOK) {
        say("usb: no control pipe");
        goto out;
    }
    memset(buf, 0, 8);
    usbd_setup_vendor(urb, URB_DIR_IN | URB_SHORT_XFER_OK, 0x52, USB_TYPE_VENDOR | USB_RECIPIENT_DEVICE | USB_DIRECTION_HOST,
                      0, 4, buf, 1);
    rc = usbd_io(urb, pipe, 0, 0, 1000);
    usbd_urb_status(urb, &status, &actual);
    say("usb: CarPlay request (vendor 0x52): result %d, %u byte(s) back", rc, (unsigned)actual);
out:
    if (pipe)
        usbd_close_pipe(pipe);
    if (urb)
        usbd_free_urb(urb);
    if (buf)
        usbd_free(buf);
    return rc;
}

/* the highest configuration with the multiplexor and NCM: its number, the multiplexor's interface, the first NCM
 * function's control and data interfaces */
static int find_carplay(struct usb* u, struct usbd_device* dev)
{
    struct usbd_desc_node* node;
    unsigned cfg, ifc, found = 0;
    for (cfg = 1; cfg <= 16; ++cfg) {
        unsigned mux = 99, ctrl = 99, data = 99;
        if (!usbd_configuration_descriptor(dev, (unsigned char)cfg, &node))
            continue;
        for (ifc = 0; ifc < 16; ++ifc) {
            usbd_interface_descriptor_t* i = usbd_interface_descriptor(dev, (unsigned char)cfg, (unsigned char)ifc, 0, &node);
            if (!i)
                continue;
            if (i->bInterfaceClass == 0xff && i->bInterfaceSubClass == 0xfe && i->bInterfaceProtocol == 0x02)
                mux = ifc;
            if (i->bInterfaceClass == 0x02 && i->bInterfaceSubClass == 0x0d && ctrl == 99)
                ctrl = ifc;
            if (i->bInterfaceClass == 0x0a && ctrl != 99 && data == 99 && ifc == ctrl + 1)
                data = ifc;
        }
        if (mux != 99 && ctrl != 99 && data != 99) {
            u->cfg = cfg;
            u->mux_ifc = mux;
            u->ncm_ctrl = ctrl;
            u->ncm_data = data;
            found = 1;
        }
    }
    return found ? 0 : -1;
}

/* the bridge board: the first configuration with an NCM function, its control and data interfaces */
static int find_ncm(struct usb* u, struct usbd_device* dev)
{
    struct usbd_desc_node* node;
    unsigned cfg, ifc;
    for (cfg = 1; cfg <= 4; ++cfg) {
        unsigned ctrl = 99, data = 99;
        if (!usbd_configuration_descriptor(dev, (unsigned char)cfg, &node))
            continue;
        for (ifc = 0; ifc < 8; ++ifc) {
            usbd_interface_descriptor_t* i = usbd_interface_descriptor(dev, (unsigned char)cfg, (unsigned char)ifc, 0, &node);
            if (!i)
                continue;
            if (i->bInterfaceClass == 0x02 && i->bInterfaceSubClass == 0x0d && ctrl == 99)
                ctrl = ifc;
            if (i->bInterfaceClass == 0x0a && ctrl != 99 && data == 99 && ifc == ctrl + 1)
                data = ifc;
        }
        if (ctrl != 99 && data != 99) {
            u->cfg = cfg;
            u->ncm_ctrl = ctrl;
            u->ncm_data = data;
            return 0;
        }
    }
    return -1;
}

/* the bulk endpoints of an interface's alternate setting into p_in / p_out */
static int open_bulk(struct usbd_device* dev, unsigned cfg, unsigned ifc, unsigned alt, struct usb_pipe* p_in,
                     struct usb_pipe* p_out, unsigned size)
{
    struct usbd_desc_node *in_node, *ep_node;
    usbd_descriptors_t *e, *bin = 0, *bout = 0;
    int k, rc;
    if (!usbd_interface_descriptor(dev, (unsigned char)cfg, (unsigned char)ifc, (unsigned char)alt, &in_node))
        return -1;
    for (k = 0; (e = usbd_parse_descriptors(dev, in_node, USB_DESC_ENDPOINT, k, &ep_node)) != 0; ++k)
        if ((e->endpoint.bmAttributes & 3) == 2) {
            if (e->endpoint.bEndpointAddress & 0x80)
                bin = e;
            else
                bout = e;
        }
    if (!bin || !bout) {
        say("usb: interface %u alternate %u has no bulk pipes", ifc, alt);
        return -1;
    }
    rc = usbd_open_pipe(dev, bin, &p_in->pipe);
    if (rc == EOK)
        rc = usbd_open_pipe(dev, bout, &p_out->pipe);
    say("usb: interface %u pipes %02x in / %02x out: %s", ifc, bin->endpoint.bEndpointAddress,
        bout->endpoint.bEndpointAddress, rc == EOK ? "open" : strerror(rc));
    if (rc != EOK)
        return -1;
    p_in->in = 1;
    p_out->in = 0;
    p_in->size = p_out->size = size;
    p_in->ep = bin->endpoint.bEndpointAddress;
    p_out->ep = bout->endpoint.bEndpointAddress;
    p_in->packet = bin->endpoint.wMaxPacketSize & 0x7ff;
    p_out->packet = bout->endpoint.wMaxPacketSize & 0x7ff;
    p_in->max_in = usb_fs_read(p_in->packet, size);
    if (p_in->max_in != size)
        say("usb: interface %u is on a full-speed link (%u-byte packets, 12 Mbit/s, not 480): reads of %u bytes "
            "at most", ifc, p_in->packet, p_in->max_in);
    p_in->urb = usbd_alloc_urb(0);
    p_out->urb = usbd_alloc_urb(0);
    p_in->buf = (unsigned char*)usbd_alloc(size);
    p_out->buf = (unsigned char*)usbd_alloc(size);
    pthread_mutex_init(&p_in->m, 0);
    cond_init_mono(&p_in->c);   /* wait_done waits on CLOCK_MONOTONIC */
    pthread_mutex_init(&p_out->m, 0);
    cond_init_mono(&p_out->c);
    return p_in->urb && p_out->urb && p_in->buf && p_out->buf ? 0 : -1;
}

/* a class request to the NCM control interface (bmRequestType a1 in / 21 out) on the default pipe: bytes moved, -1 */
static int ncm_request(struct usbd_device* dev, int in, unsigned request, unsigned value, unsigned index,
                       unsigned char* data, unsigned n)
{
    struct usbd_desc_node* node;
    usbd_descriptors_t* d = usbd_parse_descriptors(dev, 0, USB_DESC_DEVICE, 0, &node);
    struct usbd_pipe* pipe = 0;
    struct usbd_urb* urb = usbd_alloc_urb(0);
    unsigned char* buf = (unsigned char*)usbd_alloc(n ? n : 1);
    _Uint32t status = 0, actual = 0;
    int rc = -1;
    if (!d || !urb || !buf || usbd_open_pipe(dev, d, &pipe) != EOK)
        goto out;
    if (!in && n)
        memcpy(buf, data, n);
    usbd_setup_vendor(urb, in ? URB_DIR_IN | URB_SHORT_XFER_OK : URB_DIR_OUT, (unsigned short)request,
                      in ? 0xa1 : 0x21, (unsigned short)value, (unsigned short)index, buf, n);
    rc = usbd_io(urb, pipe, 0, 0, 1000);
    usbd_urb_status(urb, &status, &actual);
    if (rc == EOK) {
        if (in)
            memcpy(data, buf, actual);
        rc = (int)actual;
    } else {
        say("usb: NCM request %02x: %s, status %08x", request, strerror(rc), (unsigned)status);
        rc = -1;
    }
out:
    if (pipe)
        usbd_close_pipe(pipe);
    if (urb)
        usbd_free_urb(urb);
    if (buf)
        usbd_free(buf);
    return rc;
}

/* NTB parameters (GET_NTB_PARAMETERS 80) logged; the largest NTB the iPhone sends set to 16384 (SET_NTB_INPUT_SIZE
 * 86), the read size known to work on the multiplexor's pipes. Before the data interface's alternate setting 1, as
 * Linux's cdc_ncm. */
static void ncm_parameters(struct usb* u, struct usbd_device* dev)
{
    unsigned char p[28], v[4];
    unsigned in_max = 0;
    const int n = ncm_request(dev, 1, 0x80, 0, u->ncm_ctrl, p, sizeof(p));
    u->ntb_in = 16384;
    if (n >= 28) {
        in_max = get32le(p + 4);
        say("usb: NCM formats %04x, in: max %u, divisor %u, remainder %u, alignment %u; out: max %u, divisor %u, "
            "remainder %u, alignment %u, %u datagrams",
            get16le(p + 2), in_max, get16le(p + 8), get16le(p + 10), get16le(p + 12), get32le(p + 16),
            get16le(p + 20), get16le(p + 22), get16le(p + 24), get16le(p + 26));
    } else
        say("usb: no NCM parameters (%d bytes)", n);
    /* iPhone 17 Air, iOS 27.0.1 (F07, 2026-11-24): without a format chosen it sent blocks "ncmx" / "ncxr" (neither
     * NTB16 nor NTB32), which ncm_input skipped: no frame ever came in. Linux's cdc_ncm chooses the 16 bit format
     * (SET_NTB_FORMAT 84, value 0) whenever the device also offers 32 bit; with it the iPhone sends "NCMH". */
    if (n >= 28 && (get16le(p + 2) & 2))
        say("usb: NCM 16 bit format: %s", ncm_request(dev, 0, 0x84, 0, u->ncm_ctrl, v, 0) >= 0 ? "set" : "not set");
    if (in_max && in_max < u->ntb_in)
        u->ntb_in = in_max;
    put32le(v, u->ntb_in);
    say("usb: NCM input size %u: %s", u->ntb_in, ncm_request(dev, 0, 0x86, 0, u->ncm_ctrl, v, 4) >= 0 ? "set" : "not set");
}

/* the NCM control interface's interrupt endpoint (notifications), if it can be had: only read and logged */
static void ncm_notifications(struct usb* u)
{
    struct usbd_desc_node *in_node, *ep_node;
    usbd_descriptors_t* e;
    int k, rc;
    if (!u->ncm_ctrl_dev)
        u->ncm_ctrl_dev = attach(u, 0, u->cfg, u->ncm_ctrl, 0);
    if (!u->ncm_ctrl_dev ||
        !usbd_interface_descriptor(u->ncm_ctrl_dev, (unsigned char)u->cfg, (unsigned char)u->ncm_ctrl, 0, &in_node))
        return;
    for (k = 0; (e = usbd_parse_descriptors(u->ncm_ctrl_dev, in_node, USB_DESC_ENDPOINT, k, &ep_node)) != 0; ++k)
        if ((e->endpoint.bmAttributes & 3) == 3 && (e->endpoint.bEndpointAddress & 0x80))
            break;
    if (!e)
        return;
    rc = usbd_open_pipe(u->ncm_ctrl_dev, e, &u->ncm_int.pipe);
    say("usb: NCM notifications %02x: %s", e->endpoint.bEndpointAddress, rc == EOK ? "open" : strerror(rc));
    if (rc != EOK)
        return;
    u->ncm_int.in = u->ncm_int.interrupt = 1;
    u->ncm_int.size = 64;
    u->ncm_int.ep = e->endpoint.bEndpointAddress;
    u->ncm_int.urb = usbd_alloc_urb(0);
    u->ncm_int.buf = (unsigned char*)usbd_alloc(64);
    pthread_mutex_init(&u->ncm_int.m, 0);
    cond_init_mono(&u->ncm_int.c);
    u->have_int = u->ncm_int.urb && u->ncm_int.buf;
}

/* the NCM function's MAC address: the CDC Ethernet functional descriptor (24 / 0F) of its control interface names a
 * string of 12 hex digits */
static void read_mac(struct usb* u, struct usbd_device* dev)
{
    struct usbd_desc_node *ifc_node, *node;
    usbd_descriptors_t* d;
    int k;
    if (!usbd_interface_descriptor(dev, (unsigned char)u->cfg, (unsigned char)u->ncm_ctrl, 0, &ifc_node))
        return;
    for (k = 0; (d = usbd_parse_descriptors(dev, ifc_node, 0x24, k, &node)) != 0; ++k) {
        const unsigned char* b = (const unsigned char*)d;
        const char* s;
        unsigned i, v;
        if (b[0] < 4 || b[2] != 0x0f || !b[3])
            continue;
        s = usbd_string(dev, b[3], 0);
        if (!s || strlen(s) < 12)
            break;
        for (i = 0; i < 6; ++i) {
            if (sscanf(s + 2 * i, "%2x", &v) != 1)
                return;
            u->mac[i] = (unsigned char)v;
        }
        u->have_mac = 1;
        say("usb: NCM MAC address %s", s);
        return;
    }
    say("usb: no NCM MAC address in the descriptors");
}

/* the NCM data interface's alternate setting 1 and its pipes, our MAC address; the device is ours from now on */
static int ncm_open(struct usb* u)
{
    int rc;
    u->ncm_alt = 1;
    rc = usbd_select_interface(u->ncm_dev, (unsigned char)u->ncm_data, (unsigned char)u->ncm_alt);
    say("usb: NCM data interface %u alternate %u: %s", u->ncm_data, u->ncm_alt, rc == EOK ? "OK" : strerror(rc));
    if (rc != EOK || open_bulk(u->ncm_dev, u->cfg, u->ncm_data, u->ncm_alt, &u->ncm_in, &u->ncm_out, u->ntb_in + 2048))
        return -1;
    if (!u->have_mac) {   /* our own, locally administered */
        cp_random(u->mac, 6);
        u->mac[0] = (unsigned char)((u->mac[0] & 0xfe) | 0x02);
    }
    g_armed = 1;
    return 0;
}

static int usb_open_bridge(struct usb* u, unsigned wait_s)
{
    struct usbd_device* dev = 0;
    usbd_device_instance_t used;
    unsigned before, tries;
    int rc;
    say("usb: waiting up to %u s for the bridge board", wait_s);
    if (wait_for(0, wait_s)) {
        say("usb: no bridge board");
        return -1;
    }
    for (tries = 0; tries < 30 && !g_stop && !(dev = attach(u, 0, ~0u, ~0u, &used)); ++tries)
        usleep(200000);
    if (!dev) {
        say("usb: every interface of the bridge board is held");
        return -1;
    }
    if (find_ncm(u, dev)) {
        say("usb: the bridge board has no NCM function");
        return -1;
    }
    say("usb: bridge board: configuration %u, NCM interfaces %u / %u", u->cfg, u->ncm_ctrl, u->ncm_data);
    read_mac(u, dev);
    if (used.config != u->cfg) {
        before = count();
        rc = usbd_select_config(dev, (unsigned char)u->cfg);
        say("usb: select configuration %u: %s", u->cfg, rc == EOK ? "OK" : strerror(rc));
        if (wait_for(before, 3)) {
            usbd_disconnect(u->conn);
            dev = 0;
            if (connect_stack(u) || wait_for(0, 5))
                return -1;
        }
    }
    if (dev && used.config == u->cfg && used.iface == u->ncm_data)
        u->ncm_dev = dev;
    else if (dev && used.config == u->cfg && used.iface == u->ncm_ctrl)
        u->ncm_ctrl_dev = dev;
    for (tries = 0; tries < 30 && !u->ncm_dev && !(u->ncm_dev = attach(u, 0, u->cfg, u->ncm_data, 0)); ++tries)
        usleep(200000);
    if (!u->ncm_dev) {
        say("usb: the NCM data interface %u is not there (held by another driver?)", u->ncm_data);
        return -1;
    }
    ncm_parameters(u, u->ncm_dev);
    ncm_notifications(u);
    return ncm_open(u);
}

int usb_open(struct usb* u, unsigned wait_s)
{
    struct usbd_device* dev;
    usbd_device_instance_t used;
    unsigned before, tries;
    int rc;
    memset(u, 0, sizeof(*u));
    if (connect_stack(u))
        return -1;
    if (g_opt.wireless)
        return usb_open_bridge(u, wait_s);
    say("usb: waiting up to %u s for an iPhone", wait_s);
    if (wait_for(0, wait_s)) {
        say("usb: no iPhone");
        return -1;
    }
    cp_step(STEP_USB_MODE, "CarPlay: switching the iPhone to CarPlay mode");
    settle(2000, 15);   /* see g_removed: not while it still re-connects */
    g_busy = 0;
    /* nothing attached and nothing busy: the instances went away under us (it re-connected once more): again */
    for (tries = 0; tries < 3 && !g_stop && !(dev = attach(u, 0, ~0u, ~0u, &used)) && !g_busy; ++tries) {
        say("usb: the iPhone went away while attaching: waiting for it again");
        settle(2000, 10);
    }
    if (!dev && g_busy) {   /* held by the car's iPod handlers (plugged in at boot): those of the device that said so */
        const usbd_device_instance_t held = g_busy_inst;
        g_quiet = 1;
        if (end_ipod_handlers(held.path, held.devno))
            for (tries = 0; tries < 50 && !g_stop && !(dev = attach(u, 0, ~0u, ~0u, &used)); ++tries)
                usleep(100000);
        g_quiet = 0;
        if (dev)
            say("usb: interface %u free now", (unsigned)used.iface);
    }
    if (!dev) {
        say(g_busy ? "usb: every interface of the iPhone is held" : "usb: the iPhone did not stay connected");
        return -1;
    }
    if (find_carplay(u, dev)) {   /* not yet: the CarPlay configurations */
        before = count();
        carplay_request(dev);
        usbd_detach(dev);
        /* came more than once within that second: still re-connecting, so as before the first attach. In the logs of
         * JayJay3071/nbt-android-auto #82 (a bench, 2026.11.28 and .12.04.13) and #21 (cars, 2026.11.26) all 26
         * requests after which the iPhone came 2 or 3 times failed here, "No such device" even on the newest; the 23
         * that worked came once and were attached 1.0-1.1 s after it, which stays as it was */
        rc = wait_for(before, 15);
        if (!rc && count() > before + 1)
            settle(2000, 10);
        if (rc || !(dev = attach(u, before, ~0u, ~0u, &used)) || find_carplay(u, dev)) {
            say("usb: no CarPlay configuration (multiplexor + NCM) after the request");
            return -1;
        }
    }
    say("usb: CarPlay configuration %u: multiplexor interface %u, NCM interfaces %u / %u", u->cfg, u->mux_ifc,
        u->ncm_ctrl, u->ncm_data);
    read_mac(u, dev);
    if (used.config != u->cfg) {
        rc = usbd_select_config(dev, (unsigned char)u->cfg);   /* dev stays attached, as in the probe */
        say("usb: select configuration %u: %s", u->cfg, rc == EOK ? "OK" : strerror(rc));
        /* io-usb reports the new configuration's interfaces only to a new connection (car logs to 2026-12-14: none
         * came to this one in 3 s, 22 of 22 sessions), so a new one at once; again while it does not have them, the
         * 4th about 3 s after the select, when the old single new connection always had them */
        dev = 0;
        for (tries = 0; tries < 4; ++tries) {
            say("usb: connecting to the USB stack again for configuration %u", u->cfg);
            usbd_disconnect(u->conn);
            if (connect_stack(u))
                return -1;
            if (reported(u, 1000))
                break;
            if (g_stop)
                return -1;
        }
        if (tries == 4) {
            say("usb: configuration %u's interfaces were not reported", u->cfg);
            return -1;
        }
    }
    /* the first attachment is kept; if it is already one of the interfaces we need, it is used for it */
    if (dev && used.config == u->cfg && used.iface == u->mux_ifc)
        u->mux_dev = dev;
    else if (dev && used.config == u->cfg && used.iface == u->ncm_data)
        u->ncm_dev = dev;
    for (tries = 0; tries < 30 && !u->mux_dev && !(u->mux_dev = attach(u, 0, u->cfg, u->mux_ifc, 0)); ++tries)
        usleep(200000);
    if (!u->mux_dev) {
        say("usb: the multiplexor interface %u is not there", u->mux_ifc);
        return -1;
    }
    if (open_bulk(u->mux_dev, u->cfg, u->mux_ifc, 0, &u->mux_in, &u->mux_out, 16384))
        return -1;
    for (tries = 0; tries < 30 && !u->ncm_dev && !(u->ncm_dev = attach(u, 0, u->cfg, u->ncm_data, 0)); ++tries)
        usleep(200000);
    if (!u->ncm_dev) {
        say("usb: the NCM data interface %u is not there (held by another driver?)", u->ncm_data);
        return -1;
    }
    ncm_parameters(u, u->mux_dev);
    ncm_notifications(u);
    return ncm_open(u);
}

static void done(struct usbd_urb* urb, struct usbd_pipe* pipe, void* arg)
{
    struct usb_pipe* p = (struct usb_pipe*)arg;
    _Uint32t status = 0, actual = 0;
    (void)pipe;
    usbd_urb_status(urb, &status, &actual);
    pthread_mutex_lock(&p->m);
    p->status = (unsigned)status;
    p->actual = (unsigned)actual;
    p->done = 1;
    pthread_cond_broadcast(&p->c);
    pthread_mutex_unlock(&p->m);
}

static int wait_done(struct usb_pipe* p, unsigned ms)
{
    struct timespec t;
    int r = 0, d;
    /* CLOCK_MONOTONIC (2026-12-03): the car sets its wall clock while running; against CLOCK_REALTIME a jump ended a
     * healthy transfer's wait at once or stretched it */
    deadline_mono(&t, ms);
    pthread_mutex_lock(&p->m);
    while (!p->done && (r == 0 || r == EINTR))
        r = pthread_cond_timedwait(&p->c, &p->m, &t);
    d = p->done;
    pthread_mutex_unlock(&p->m);
    return d;
}

/* Transfers are given to the USB stack WITHOUT a time limit, and the waiting is done here. With a limit the stack
 * (io-usb) keeps a timer inside the transfer's memory; when this program ended while such transfers were still
 * running (three readers with 1 s limits, always), the stack at times kept the timer of a transfer whose memory it
 * had already released and crashed on its next timer tick - and with it the whole head unit restarted (car
 * 2026-11-26 17:32: io-usb core, SIGSEGV in its timer list on an unmapped transfer page). So: no timers in the
 * stack; a read that brings nothing in time stays with the stack and the next call goes on waiting for it; only a
 * write that does not finish is aborted; usb_close() ends everything that is still running before it disconnects. */
static volatile int g_closing;

int usb_xfer(struct usb_pipe* p, void* data, unsigned n, unsigned ms, unsigned* actual)
{
    int rc = EOK;
    *actual = 0;
    if (n > p->size || g_closing || (g_gone && !p->pending))
        return EINVAL;
    if (!p->pending) {
        if (!p->in)
            memcpy(p->buf, data, n);
        else if (p->max_in && n > p->max_in)
            n = p->max_in;   /* full-speed link: see usb_fs_read */
        p->done = 0;
        if (p->interrupt)
            usbd_setup_interrupt(p->urb, URB_DIR_IN | URB_SHORT_XFER_OK, p->buf, n);
        else
            usbd_setup_bulk(p->urb, p->in ? URB_DIR_IN | URB_SHORT_XFER_OK : URB_DIR_OUT, p->buf, n);
        rc = usbd_io(p->urb, p->pipe, done, p, USBD_TIME_INFINITY);
        if (rc != EOK)
            return rc;
        p->pending = 1;
    }
    if (!wait_done(p, ms)) {
        if (p->in)
            return ETIMEDOUT;   /* still with the stack: the next call waits for the same transfer */
        usbd_abort_pipe(p->pipe);
        if (!wait_done(p, 2000)) {   /* the stack still owns the buffer: no further transfer on this pipe */
            say("usb: a transfer did not end after its abort");
            return EIO;
        }
        rc = ETIMEDOUT;
    }
    p->pending = 0;
    /* for the next car log (2026-12-17): a transfer that did not end as complete, other than the abort of a write that
     * timed out above and those of usb_close */
    if (rc == EOK && !g_closing && (p->status & USBD_URB_STATUS_MASK) != USBD_STATUS_CMP && p->odd++ < 5)
        say("usb: pipe %02x: a transfer ended with status %08x, %u bytes moved%s", p->ep, p->status, p->actual,
            p->odd == 5 ? " (not logged any more)" : "");
    *actual = p->actual;
    if (p->in && p->actual)
        memcpy(data, p->buf, p->actual);
    if (rc == EOK && p->status && !p->actual && p->in) {
        rc = ETIMEDOUT;   /* a read that ends with a status and nothing in it: as "nothing came" */
        if (p->status & 0x0a000000u)   /* ended with an error or aborted: the callers try again at once */
            usleep(50000);
    }
    return rc;
}

void usb_close(struct usb* u)
{
    struct usb_pipe* all[5];
    unsigned i, round, left = 0;
    all[0] = &u->mux_in;
    all[1] = &u->mux_out;
    all[2] = &u->ncm_in;
    all[3] = &u->ncm_out;
    all[4] = &u->ncm_int;
    g_closing = 1;   /* no new transfers */
    /* what is still with the stack is ended and waited for BEFORE the connection goes (see usb_xfer); twice, for a
     * reader that was just handing a transfer over */
    for (round = 0; round < 2 && u->conn; ++round) {
        left = 0;
        for (i = 0; i < 5; ++i) {
            struct usb_pipe* p = all[i];
            if (!p->pipe || !p->pending || p->done)
                continue;
            usbd_abort_pipe(p->pipe);
            if (!wait_done(p, 2000))
                ++left;
        }
        usleep(100000);
    }
    if (left)   /* without timers in the stack nothing of ours is left behind in it either way */
        say("usb: %u transfer(s) did not end before the disconnect", left);
    if (u->conn)
        usbd_disconnect(u->conn);
    u->conn = 0;
}

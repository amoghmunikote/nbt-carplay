/* nbt_wifi: the USB Wi-Fi stick on the car's USB port (QNX usbdi): finding it, its registers (vendor request 0x05),
 * its bulk pipes.
 * SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Valentin Radu
 * (license and the section 7 permission for the head unit's libraries: NOTICE.md, "GPLv3 parts")
 */
#ifndef NBT_WIFI_USB_H
#define NBT_WIFI_USB_H

struct wusb;

struct wusb_id {
    unsigned vendor, product;
    const char* name;
    int rtw88;   /* driven by Linux's rtw88 (rtw88/), else by FreeBSD's rtwn (rtwn/) */
};
extern const struct wusb_id WUSB_IDS[];   /* the sticks nbt_wifi drives (nbt_wifi.c) */

int wusb_start(void);            /* connect to the USB stack: 0, -1 */
void wusb_stop(void);
/* a known stick is plugged in (at least one of its interfaces was reported): its table entry, else 0 */
const struct wusb_id* wusb_present(void);
/* attach to it, its pipes: 0 = none (logged) */
struct wusb* wusb_open(void);
int wusb_gone(const struct wusb* u);   /* unplugged (or a transfer found it gone) */
int wusb_wedged(const struct wusb* u); /* a bulk-out abort did not end: pipe stuck, must reset */
unsigned wusb_nout(const struct wusb* u);   /* bulk-out pipes */
/* the registers: n bytes at addr; 0, or an errno (ENXIO: the stick is gone) */
int wusb_reg(struct wusb* u, int in, unsigned addr, void* buf, unsigned n);
/* one buffer to bulk-out pipe i (0 .. wusb_nout - 1), waiting at most ms: 0, else an errno */
int wusb_out(struct wusb* u, unsigned i, const void* buf, unsigned n, unsigned ms);
/* one bulk-in transfer: bytes into buf (up to n), 0 = nothing within ms, -1 = an error / gone */
int wusb_in(struct wusb* u, void* buf, unsigned n, unsigned ms);
int wusb_close(struct wusb* u);    /* every transfer ended, then detached; returns transfers still left (> 0) */
void wusb_spin_us(unsigned us);    /* a short busy wait (rtwn_delay) */

#endif

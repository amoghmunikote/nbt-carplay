/* nbt_carplay: the iPhone on the car's USB port (QNX usbdi).
 * SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Valentin Radu
 */
#ifndef NBT_CARPLAY_USB_H
#define NBT_CARPLAY_USB_H

#include <pthread.h>

struct usbd_connection;
struct usbd_device;
struct usbd_pipe;
struct usbd_urb;

/* one bulk pipe with its own transfer, buffer and completion (one thread at a time per pipe) */
struct usb_pipe {
    struct usbd_pipe* pipe;
    struct usbd_urb* urb;
    unsigned char* buf;
    unsigned size;
    unsigned ep, packet;   /* endpoint address, its largest packet (64: a full-speed link) */
    unsigned max_in;       /* the most one read asks the stack for (0: size); see usb_fs_read */
    unsigned odd;          /* completions with an unexpected status, logged up to 5 */
    int in, interrupt;
    pthread_mutex_t m;
    pthread_cond_t c;
    int done;
    int pending;   /* a transfer is with the USB stack (a read that timed out here stays there for the next call) */
    unsigned status, actual;
};

struct usb {
    struct usbd_connection* conn;
    struct usbd_device *mux_dev, *ncm_dev, *ncm_ctrl_dev;
    struct usb_pipe mux_in, mux_out, ncm_in, ncm_out, ncm_int;
    unsigned cfg, mux_ifc, ncm_ctrl, ncm_data, ncm_alt;
    unsigned ntb_in;   /* the largest NTB the iPhone sends us (our read size) */
    int have_int;      /* ncm_int: the NCM function's notifications */
    unsigned char mac[6];
    int have_mac;
};

/* Reads on a full-speed link (car 2026-12-17, 7 captures): when the iPhone fails to start at high speed on the
 * car's EHCI controller ("EHCI - Error on Control Transfer" x32, "Get device descriptor failed 5"), it comes up on the
 * full-speed companion controller (OHCI, slog "bus 1 ... speed 0"), with 64-byte bulk packets. There a read of 16384
 * (multiplexor) or 18432 bytes (NCM) is more than one OHCI transfer descriptor. Most likely a short packet ends the
 * read in its first descriptor while the others stay queued and take the start of the iPhone's NEXT transfer, which
 * nobody gets: io-usb logs "udi__async_cbf: invalid urb ...", one at a time on the multiplexor (ep 133 = 0x85), in
 * threes on NCM (ep 136 = 0x88). Of the 328 such lines in the 7 captures 327 said path 1, that bus (the other came
 * while the iPhone re-connected there). On the multiplexor the lost bytes were the lockdown or TLS answer (TLS timed
 * out 8 s after an ep 133 line, lockdown 10 s after one: their two waits); on NCM each matched an "ncm: N bytes outside
 * a block skipped" in the same second (there lwIP's TCP sends again; nobody does on the multiplexor). So on a
 * full-speed link no read asks for more than 4096 bytes: always one descriptor, whatever the buffer's offset in its
 * page. Both readers put a frame together from as many reads as it takes. High speed (EHCI, 512-byte packets) stays as
 * it was: EHCI skips the rest of a read after a short packet. */
static inline unsigned usb_fs_read(unsigned packet, unsigned n)
{
    return packet && packet < 512 && n > 4096 ? 4096 : n;
}

int usb_open(struct usb* u, unsigned wait_s);   /* the iPhone in its CarPlay configuration, pipes open */
/* one transfer (the pipe's status in p->status): out = data sent; in = up to n bytes into data; *actual: bytes moved. 0 = done, ETIMEDOUT, other */
int usb_xfer(struct usb_pipe* p, void* data, unsigned n, unsigned ms, unsigned* actual);
int usb_gone(void);                             /* the iPhone was unplugged */
void usb_close(struct usb* u);

#endif

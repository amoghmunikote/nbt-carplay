/* nbt_carplay: lockdown and the carkit service over the USB multiplexor.
 * SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Valentin Radu
 */
#ifndef NBT_CARPLAY_LOCKDOWN_H
#define NBT_CARPLAY_LOCKDOWN_H

struct usb;
struct stream;

/* multiplexor, pairing if needed ("Trust"), TLS session, com.apple.carkit.service (TLS): the stream for iAP2 */
int carkit_connect(struct usb* u, struct stream** out);
void carkit_close(void);
int stream_write(struct stream* s, const unsigned char* b, unsigned n);
int stream_read_some(struct stream* s, unsigned char* b, unsigned n, unsigned ms);   /* bytes, 0 = none, -1 */

/* What of a TCP segment's payload over the multiplexor is new (2026-12-17): the iPhone's segment starts at seq with len
 * bytes, `expect` is the next byte we wait for. 0 = all of it was had already (a repeat), -1 = it starts after
 * `expect` (bytes before it were lost on the way: car logs of 2026-12-17, full-speed link), else the bytes to take,
 * *skip of them at the start were had already. Before, every payload was taken whatever its seq, so a lost or repeated
 * piece went into the TLS stream unnoticed. Sequence numbers wrap: compared as their difference. */
static inline int tcp_new_part(unsigned seq, unsigned len, unsigned expect, unsigned* skip)
{
    const unsigned behind = expect - seq;   /* bytes of it had already; "negative" (top bit set): it starts after */
    *skip = 0;
    if (behind & 0x80000000u)
        return -1;
    if (behind >= len)
        return 0;
    *skip = behind;
    return (int)(len - behind);
}

#endif

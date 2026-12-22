/* The head unit's Bluetooth address, from BMW's file: the one address each car has of its own. The car's ID for the
 * iPhone (nbt_carplay.c, car_id) and the address of the head unit's own Wi-Fi module (wifi_onboard.c) are made of it.
 * SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Valentin Radu
 * (license and the section 7 permission for the head unit's libraries: NOTICE.md, "GPLv3 parts")
 */
#ifndef NBT_BT_ADDRESS_H
#define NBT_BT_ADDRESS_H

#define BDADDR "/fs/sda1/opt/conn/bdaddr.txt"

static inline int is_hex(int c)
{
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

/* the first run of 12 hex digits in s as an address (its exact format is not known here): 0, -1 */
static inline int hex12(const char* s, unsigned char m[6])
{
    while (*s) {
        const char* e = s;
        unsigned digits = 0;
        while (*e && (is_hex(*e) || *e == ':' || *e == '-')) {
            digits += is_hex(*e) != 0;
            ++e;
        }
        if (digits == 12) {
            unsigned k = 0;
            for (; s < e; ++s) {
                unsigned v;
                if (!is_hex(*s))
                    continue;
                v = *s <= '9' ? (unsigned)(*s - '0') : (unsigned)((*s | 0x20) - 'a' + 10);
                if (k % 2 == 0)
                    m[k / 2] = (unsigned char)(v << 4);
                else
                    m[k / 2] |= (unsigned char)v;
                ++k;
            }
            return 0;
        }
        s = *e ? e + 1 : e;
    }
    return -1;
}


/* the car's own address made of it, marked as self-assigned (9c:.. -> 9e:..): the head unit's own Wi-Fi module gets it and the
 * iPhone knows the car by it. Not the Bluetooth address itself: told that one, the iPhone joined the Wi-Fi, was asked "Use
 * CarPlay", and never opened CarPlay (car 2026-12-17) */
static inline void car_address(unsigned char m[6])
{
    m[0] = (unsigned char)((m[0] | 2) & 0xfe);
}

#endif

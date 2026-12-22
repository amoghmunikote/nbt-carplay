/* vin7.h: the last 7 characters of the car's VIN, for the access point's name, "BMW " and the last 5 of them (docs/WIRELESS-LOCAL-WIFI.md).
 * The HMI plugin gets the VIN from iDrive's car data (CDS vehicle.VIN) and leaves only these 7 in VIN7_FILE; nbt_wifi keeps
 * them in VIN7_KEPT, so from the second start on the name is known at once. Host test: test_wifi_host.c.
 * SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Valentin Radu
 * (license and the section 7 permission for the head unit's libraries: NOTICE.md, "GPLv3 parts")
 */
#ifndef NBT_VIN7_H
#define NBT_VIN7_H

#include <stdio.h>
#include <string.h>

#define VIN7_FILE "/fs/ram3/nbt-cp-vin7"                                  /* the plugin, RAM */
#define VIN7_KEPT "/var/opt/hmi/data/rw/NbtAppleCarplayRT/wifi.vin7"       /* nbt_wifi, written only when it changes */

/* text: a CDS value ({"VIN":"WBA..."}), a whole VIN or its last 7 characters. The last run of exactly 17 or 7 letters and
 * digits with at least 4 digits in its last 7 (a BMW serial number; never a key's name): 1 and out, capitals; else 0 */
static inline int vin7_from(const char* text, char out[8])
{
    int found = 0;
    while (*text) {
        size_t n = 0, i;
        unsigned digits = 0;
        while ((text[n] >= '0' && text[n] <= '9') || (text[n] >= 'A' && text[n] <= 'Z') || (text[n] >= 'a' && text[n] <= 'z'))
            ++n;
        if (n == 17 || n == 7) {
            const char* p = text + n - 7;
            for (i = 0; i < 7; ++i)
                digits += p[i] >= '0' && p[i] <= '9';
            if (digits >= 4) {
                for (i = 0; i < 7; ++i)
                    out[i] = (char)(p[i] >= 'a' && p[i] <= 'z' ? p[i] - 32 : p[i]);
                out[7] = 0;
                found = 1;
            }
        }
        text += n ? n : 1;
    }
    return found;
}

/* what the car is called over Wi-Fi and in CarPlay, the same as its Bluetooth: "BMW " and the VIN's last 5 (user 2026-12-17);
 * vin7 empty or 0: "BMW NBT" */
static inline void car_name(const char* vin7, char* out, size_t size)
{
    snprintf(out, size, "BMW %s", vin7 && strlen(vin7) == 7 ? vin7 + 2 : "NBT");
}

/* the 7 characters in one of the two files: 1, 0 */
static inline int vin7_read(const char* path, char out[8])
{
    char b[64];
    size_t n;
    FILE* f = fopen(path, "r");
    if (!f)
        return 0;
    n = fread(b, 1, sizeof(b) - 1, f);
    fclose(f);
    b[n] = 0;
    return vin7_from(b, out);
}

#endif

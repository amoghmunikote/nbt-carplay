/* The phones' Bluetooth side of wireless Android Auto and CarPlay over NBT's stock WICOME Bluetooth stack (nbt_btlink).
 *
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 */
#ifndef NBT_AA_BT_H
#define NBT_AA_BT_H

struct wl_up;

/* Register both services and answer / ask the phones, in a thread of its own. port: Android Auto's TCP port. */
int aa_bt_start(unsigned short port);

/* The access point a phone is told about; 0 = none now. */
void aa_bt_update(const struct wl_up* up);

/* Ten times a second: what the car's phones are to be asked, and the answers that had to wait. */
void aa_bt_tick(void);

/* A line in the log, with the seconds since the start. */
void bt_say(const char* fmt, ...) __attribute__((format(printf, 1, 2)));

/* The links ended, both services deregistered, the thread joined. */
void aa_bt_stop(void);

#endif

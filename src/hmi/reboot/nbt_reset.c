/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Valentin Radu
 *
 * nbt_reset - reboot the NBT head unit from the head unit itself.
 * Sends UDS 11 01 (hardReset) to ECU 0x63 (head unit) through the head unit's own diagnostic server, port 6801 at
 * 127.0.0.1 (hsfz.h), the same request as nbt_reset.py on the laptop and Tool32's STEUERGERAETE_RESET.
 *   nbt_reset       reset
 *   nbt_reset -n    only connect to the diagnostic server, no reset (test)
 * Run by the HMI plugin from Advanced > Reboot, and by the installer after an install.
 *
 * Until 2026-12-07 the request went to the car's gateway (ZGW), which passed it back to the head unit: its address was
 * stored by the installer, searched by broadcast and in the ARP table when it no longer answered, and still failed
 * when the gateway had picked a new one. The head unit's own server listens on every interface (hsfz.h), so now there
 * is nothing to find (user 2026-12-07: no search, no stored address, no fallback). Not car-tested.
 *
 * Right before the reset (2026-12-06, user): the running slot's "unproven" mark goes (/fs/ram3/nbt-cp-slot/unproven,
 * through the loader's link, see src/hmi/cp_loader.c). A reboot of ours is no crash: without this, a reboot within
 * 2 minutes of iDrive's start would leave the mark, and the loader would take the slot for broken.
 *
 * Exit code: 0 reset accepted (or -n: connected), 1 diagnostic server not reachable, 2 reset refused, 3 no answer.
 * Every step goes to stdout (the plugin: /fs/ram3/nbt-reboot.log).
 */
#include "../../common/nbt_paths.h"
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include "hsfz.h"

int main(int argc, char **argv)
{
    static const unsigned char req[2] = {0x11, 0x01};
    static unsigned char resp[1024];
    char err[96];
    int s, r, test = argc > 1 && strcmp(argv[1], "-n") == 0;

    s = hsfz_connect(HSFZ_HOST, HSFZ_PORT, 2000, err, sizeof(err));
    if (s < 0) {
        printf("diagnostic server %s:%d: %s\n", HSFZ_HOST, HSFZ_PORT, err);
        return 1;
    }
    printf("diagnostic server %s:%d: connected\n", HSFZ_HOST, HSFZ_PORT);
    fflush(stdout);
    if (test) { printf("no reset sent (-n)\n"); return 0; }
    if (unlink(NBT_RAM_SLOT_UNPROVEN) == 0) printf("the running slot's mark removed\n");

    r = hsfz_request(s, req, sizeof(req), resp, sizeof(resp), 5000, stdout);
    if (r >= 2 && resp[0] == 0x51 && resp[1] == 0x01) { printf("reset accepted (51 01), rebooting\n"); return 0; }
    if (r >= 3 && resp[0] == 0x7F) { printf("reset refused: 7F 11 %02X\n", resp[2]); return 2; }
    if (r > 0) { printf("unexpected answer, %d bytes\n", r); return 3; }
    printf("no answer: %s\n", hsfz_error(r));
    return 3;
}

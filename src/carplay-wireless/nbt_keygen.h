/* What nbt_keygen, nbt_carplay and the plugin agree on about the pairing keys (nbt_keygen.c).
 * SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Valentin Radu
 * (license and the section 7 permission for the head unit's libraries: NOTICE.md, "GPLv3 parts")
 */
#ifndef NBT_KEYGEN_H
#define NBT_KEYGEN_H

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <sys/stat.h>

#define KEYGEN_ROOT "pair-root-key.pem"          /* in the state directory, NbtAppleCarplayRT/carplay */
#define KEYGEN_HOST "pair-host-key.pem"
#define KEYGEN_PID "/fs/ram3/nbt-keygen.pid"     /* its process ID, while it runs */

static inline int keygen_have(const char* dir, const char* name)
{
    char path[300];
    struct stat st;
    snprintf(path, sizeof(path), "%s/%s", dir, name);
    return stat(path, &st) == 0 && st.st_size > 0;
}

static inline int keygen_running(void)
{
    int pid = 0;
    FILE* f = fopen(KEYGEN_PID, "r");
    if (!f)
        return 0;
    if (fscanf(f, "%d", &pid) != 1)
        pid = 0;
    fclose(f);
    return pid > 0 && (kill(pid, 0) == 0 || errno == EPERM);
}

#endif

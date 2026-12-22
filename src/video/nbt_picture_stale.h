/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Valentin Radu. GNU GPL version 3 with the additional permission in NOTICE.md (GPLv3 parts). */
/* nbt_picture_stale.h: when nbt_decoder takes the phone's picture off the screen because none has come for a while.
 *
 * No picture for stale_ms, counted from the later of the last picture and the last moment our page was away. While the
 * page is away the phone's pictures are not passed on at all (NBT_CP_BG_FOCUS: CarPlay drops them and asks for a key
 * frame after the return, CarPlay pauses its video), so that time says nothing about the phone. Counted from the
 * last picture alone (until 2026-12-14), every return after more than 5 s showed the page underneath until the key
 * frame came (0.07 to 1 s in the logs of 11 cars), and a return after a little less showed the picture, took it away
 * and showed it again.
 * last_picture: the last picture or, when later, the phone's last sign of life (CP_ALIVE): a still screen sends none.
 * stale_ms 0 = never. All times in ms on one clock; away_at 0 = the page has not been away.
 */
#pragma once

static inline int picture_stale(long long now, long long last_picture, long long away_at, long stale_ms)
{
    return stale_ms && now - (last_picture > away_at ? last_picture : away_at) >= stale_ms;
}

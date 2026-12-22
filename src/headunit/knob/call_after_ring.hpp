// call_after_ring.hpp - when natp's call path (AmxHandsfree_NAD) may be asked for after a ring (CarPlay-only calls).
//
// An answered incoming call goes ring -> call: nbt_knob releases the ring's focus (0x80, connection 093), then adds
// natp's scenario, and natp opens /input_stereo_4 for the call's sound. On an F30 (NBT_B13322A, valinet/nbt-aacp
// discussion 45, 2026-12-13) every answered call was silent one way: the caller unheard, the driver heard.
//   - The car took 093 out of the 100E table 666 ms after the ring's ReleaseFocus (502.347 -> 503.013 s), and its
//     ring process (RingWPProcess) closed /input_stereo_4 then (00:08:23 in the slog). The car's teardown after the
//     outgoing call's ReleaseFocus took as long (472.548 -> 473.178 s).
//   - The scenario went out at 502.586 s, in that window. natp opened /input_stereo_4 at 502.613 s, timed out on it at
//     502.706 s and logged "TIMEOUT recovery mode : AUDIO IS NOT AUDIBLE until next audio close" every 0.8 s until the
//     call ended. nbt_carplay wrote the caller's voice the whole time (625 frames per 5 s, none failed), and natp's
//     uplink ran. Outgoing calls (no ring before them) had no timeout.
// So after a ring the scenario waits until 093 has left the table, and kSettleMs more: the slog has the ring process's
// close only to the second, the same second as the table change. If the car never takes 093 out (no table, another
// software), it goes on kMaxMs after the release, as before plus that wait. nbt_carplay waits 6 s for the scenario
// (cp_tel.c, wait_have): enough for both.
#pragma once

namespace callring {

enum { kSettleMs = 300, kMaxMs = 2000 };

// ringStep: the ring focus's step (0 down, see TelFocus); ringInTable: its connection 093 still counted ours (in the
// table since our request); releasedMs: when its ReleaseFocus went out (0 never); goneMs: when 093 left the table after
// that (0 not seen); now: the main loop's clock (ms)
inline bool mayStart(int ringStep, bool ringInTable, long long releasedMs, long long goneMs, long long now) {
    if (ringStep != 0) return false;                         // the ring's focus is released first (as before)
    if (!releasedMs || now - releasedMs >= kMaxMs) return true;   // no ring before it, or the car never took 093 out
    if (ringInTable) return false;                           // 093 still in the table: the ring's sound still up
    return !goneMs || now - goneMs >= kSettleMs;
}

}  // namespace callring

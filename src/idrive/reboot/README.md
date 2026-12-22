# nbt_reset - diagnosis from the head unit itself

nbt_reset talks UDS to the head unit (0x63) through its own diagnostic server: `NbtDiagHuHighApp`, HSFZ on port 6801.
It listens on every interface (its socket is bound to 0.0.0.0; user's analysis of the car's binary, 2026-12-07), so
nbt_reset connects to `127.0.0.1:6801` and needs no address at all. Its packet filter (`pf_OBD_*.conf`) only covers the
external interface. The frame, the acknowledgement and the replies: `hsfz.h` (as EdiabasLib's Ethernet interface).
Not car-tested this way: until 2026-12-07 nbt_reset went through the car's gateway (ZGW), which passed the request back
to the head unit (car 2026-11-12: accepted, the head unit rebooted); its address had to be stored, searched for, and
changed now and then.

## nbt_reset - Advanced > Reboot

Advanced > **Reboot** -> "Reboot head unit now?" -> **Yes** (pages 33 / 34 of `src/idrive/NbtAndroidAuto.xml`, code in
`src/idrive/aa_entry_plugin.cpp`), also About's "Reboot and use slot B" and the installer after an install. It sends
UDS `11 01` (hardReset), the same request as Tool32's `STEUERGERAETE_RESET`. No HMI process is stopped.

Right before the reset, nbt_reset removes the running slot's "unproven" mark (`/fs/ram3/nbt-aa-slot/unproven`,
2026-12-06): a reboot of ours is no crash, so the loader must not take the slot for broken. It is in each slot's
folder (`/fs/ram3/nbt-aa-slot/nbt_reset` for the running one).

Exit code: 0 reset accepted, 1 diagnostic server not reachable, 2 reset refused, 3 no answer. Log:
`/fs/ram3/nbt-reboot.log` (nbt_reset's output), the plugin's decisions in `/fs/ram3/nbt-aa-plugin.log`.
Test without a reset: `nbt_reset -n` (only connects). It needs `libsocket.so.3`, which a command run directly through
`ssh host "..."` does not find (no login profile); there, prefix the HMI's library path:
`LD_LIBRARY_PATH=/lib:/opt/sys/lib:/boot/lib:/opt/hmi/lib nbt_reset -n`. The plugin passes the HMI's environment.

In the emulator a fake server plays `NbtDiagHuHighApp` (`scripts/emulator/fake_diag.c`).

## From a PC: `scripts/nbt_reset.py`

The same reset from a laptop on the ENET cable, through the car's gateway (from the laptop the gateway is the way in),
Python 3 standard library only:

    python scripts\nbt_reset.py                 find the gateway with the HSFZ 6811 broadcast, then reset
    python scripts\nbt_reset.py --host IP       skip discovery, use this gateway address
    python scripts\nbt_reset.py --type 2        1 hardReset (default), 2 keyOffOnReset, 3 softReset

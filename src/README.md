# Source map

What runs on the head unit, which source files it is built from, and how the parts talk to each other. Build commands
and the QNX setup are in [README.md](../README.md#building).

## The processes on the NBT

```
boot.sh (src/service/nbt-cp-boot.sh, started by the HMI plugin 15 s after the HMI)
 ├─ native_service ............ supervisor: finds the iPhone, starts one session after the other
 │   ├─ accessory_window ...... keeps the stock USB stack away from the phone (whole service life)
 │   ├─ nbt_knob .............. iDrive controller (MOST, observe-only) ──▶ input.fifo
 │   ├─ nbt_decoder ........... annexb.fifo ▶ the picture on iDrive (kept across sessions)
 │   └─ per session: nbt_carplay
 │             USB ▶ pairing, iAP2, AirPlay ▶ H.264 ▶ annexb.fifo, sound ▶ the amplifier
 │             input.fifo ▶ controller ▶ iPhone
 │             navigation status ▶ nav.state
 └─ nbt_cluster ............... nav.state ▶ instrument cluster (MOST HUDTerminal): arrow, distance, street, shields
libNbtAppleCarplay.so (loader) ▶ libNbtAppleCarplayMain.so (HMI plugin, slot A or B) ▶ page, settings, About, boot.sh
```

Runtime directory: `/fs/ram3/nbt-cp-native` (RAM). Installed package: `/var/opt/hmi/data/rw/NbtAppleCarplayRT` (the
settings, and the slots `slot-a/` and `slot-b/`, each a complete version) and `/var/opt/hmi/data/rw/Plugins/NbtAppleCarplay`
(the loader and the manifest).

## Programs and their sources

| Program | Sources | Notes |
|---|---|---|
| `native_service` | `headunit/nbt_native_service.c` | Start here: the file header explains the whole session flow and the mode files. |
| `nbt_carplay` | `carplay/` | CarPlay. |
| `accessory_window` | `headunit/accessory_window.c` | Adapted from NBT-AAD. |
| `nbt_knob` | `headunit/knob/nbt_knob.cpp` + `knob/ref/` | |
| `nbt_decoder` | `headunit/decoder/nbt_decoder.c` + FFmpeg 2.8.22 (`decoder/ffmpeg/`, `scripts/ffmpeg_qnx.py`, `scripts/build_qnx.py`) | |
| `nbt_cluster` | `headunit/knob/nbt_cluster.cpp` + `knob/ref/` | |
| `libNbtAppleCarplayMain.so` | `idrive/cp_entry_plugin.cpp`, `idrive/nbt_image_abi.hpp`, `idrive/NbtAppleCarplay.xml`, `idrive/make_cp_entry_resources.py` | The plugin, in a slot. Links against two libraries from the head unit (see DEVELOPMENT.md). |
| `libNbtAppleCarplay.so` | `idrive/cp_loader.c`, `idrive/NbtAppleCarplay.manifest` | The loader iDrive loads: picks the slot, the USB stick, the broken mark; no library named. |

`headunit/knob/ref/` is the MOST/DSI client and iDrive controller decoder from NBT-AAD (PolyForm Noncommercial,
notices kept in every file), adapted to this NBT.

## Tests and diagnostics (VM)

- `carplay/test_*_host.c`, `headunit/knob/test_*_host.cpp`, `headunit/decoder/test_*_host.c`: host tests.
- `headunit/usb_inventory.c`, `connection_inventory.c`: read-only diagnostics used while
  exploring the head unit.
- `idrive/check_plugin.c`: loads a plugin library in the VM to check its symbols, without starting it.
- `hello_nbt.c`: toolchain smoke test (`build.cmd`).

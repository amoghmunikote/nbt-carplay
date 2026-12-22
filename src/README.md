# Source map

What runs on the head unit, which source files it is built from, and how the parts talk to each other. Build commands
and the QNX setup are in [docs/DEVELOPMENT.md](../docs/DEVELOPMENT.md). Old experiments are in
[experiments/](../experiments/), not here.

## The processes on the NBT

```
boot.sh (scripts/nbt-aa-boot.sh, started by the HMI plugin 15 s after the HMI)
 ├─ native_service ............ supervisor: finds the iPhone, starts one session after the other
 │   ├─ accessory_window ...... keeps the stock USB stack away from the phone (whole service life)
 │   ├─ nbt_knob .............. iDrive controller (MOST, observe-only) ──▶ input.fifo
 │   ├─ nbt_decoder ........... annexb.fifo ▶ the picture on iDrive (kept across sessions)
 │   └─ per session: nbt_carplay
 │             USB ▶ pairing, iAP2, AirPlay ▶ H.264 ▶ annexb.fifo, sound ▶ the amplifier
 │             input.fifo ▶ controller ▶ iPhone
 │             navigation status ▶ nav.state
 └─ nbt_cluster ............... nav.state ▶ instrument cluster (MOST HUDTerminal): arrow, distance, street, shields
libNbtAndroidAuto.so (loader) ▶ libNbtAndroidAutoMain.so (HMI plugin, slot A or B) ▶ page, settings, About, boot.sh
```

Runtime directory: `/fs/ram3/nbt-aa-native` (RAM). Installed package: `/var/opt/hmi/data/rw/NbtAndroidAutoRT` (the
settings, and the slots `slot-a/` and `slot-b/`, each a complete version) and `/var/opt/hmi/data/rw/Plugins/NbtAndroidAuto`
(the loader and the manifest).

## Programs and their sources

| Program | Sources | Notes |
|---|---|---|
| `native_service` | `android_auto/nbt_native_service.c` | Start here: the file header explains the whole session flow and the mode files. |
| `nbt_carplay` | `carplay/` | CarPlay. Background: [docs/CARPLAY.md](../docs/CARPLAY.md). |
| `accessory_window` | `android_auto/accessory_window.c` | Adapted from NBT-AAD. |
| `nbt_knob` | `android_auto/knob/nbt_knob.cpp` + `knob/ref/` | |
| `nbt_decoder` | `android_auto/decoder/nbt_decoder.c` + FFmpeg 2.8.22 (`decoder/ffmpeg/`, `scripts/ffmpeg_qnx.py`, `scripts/build_qnx.py`) | Background: [docs/DECODER.md](../docs/DECODER.md). |
| `nbt_cluster` | `android_auto/knob/nbt_cluster.cpp` + `knob/ref/` | Background: [docs/CLUSTER-HUDTERMINAL.md](../docs/CLUSTER-HUDTERMINAL.md). |
| `libNbtAndroidAutoMain.so` | `idrive/aa_entry_plugin.cpp`, `idrive/nbt_image_abi.hpp`, `idrive/NbtAndroidAuto.xml`, `idrive/make_aa_entry_resources.py` | The plugin, in a slot. Links against two libraries from the head unit (see DEVELOPMENT.md). |
| `libNbtAndroidAuto.so` | `idrive/aa_loader.c`, `idrive/NbtAndroidAuto.manifest` | The loader iDrive loads: picks the slot, the USB stick, the broken mark; no library named. |

`android_auto/knob/ref/` is the MOST/DSI client and iDrive controller decoder from NBT-AAD (PolyForm Noncommercial,
notices kept in every file), adapted to this NBT.

## Tests and diagnostics (VM)

- `carplay/test_*_host.c`, `android_auto/knob/test_*_host.cpp`, `android_auto/decoder/test_*_host.c`: host tests.
- `android_auto/usb_inventory.c`, `connection_inventory.c`: read-only diagnostics used while
  exploring the head unit.
- `idrive/check_plugin.c`: loads a plugin library in the VM to check its symbols, without starting it.
- `hello_nbt.c`: toolchain smoke test (`build.cmd`).

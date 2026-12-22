# Source map

What runs on the head unit, which source files it is built from, and how the parts talk to each other. How to build: [installer/README.md](../installer/README.md#building).

## The processes on the NBT

```
boot.sh (src/service/nbt-cp-boot.sh, started by the HMI plugin 15 s after the HMI)
 ├─ native_service ............ supervisor: key inside or car on? then one session after the other
 │   ├─ accessory_window ...... keeps iDrive's iPod driver off a charging iPhone (whole service life)
 │   ├─ nbt_knob .............. iDrive controller (MOST, observe-only) ──▶ input.fifo
 │   ├─ nbt_decoder ........... annexb.fifo ▶ the picture on iDrive (kept across sessions)
 │   ├─ nbt_iapgate, nbt_btlink  the car's Bluetooth channel to the iPhone (/dev/IAP1)
 │   ├─ nbt_wifi .............. access point on the car's Wi-Fi module (while CarPlay is allowed) ◀▶ wifi.sock
 │   └─ per session: nbt_carplay
 │             Bluetooth ▶ iAP2; wifi.sock ▶ AirPlay ▶ H.264 ▶ annexb.fifo, sound ▶ the amplifier
 │             input.fifo ▶ controller ▶ iPhone
 │             navigation status ▶ nav.state
 └─ nbt_cluster ............... nav.state ▶ instrument cluster (MOST HUDTerminal): arrow, distance, street, shields
libNbtAppleCarplay.so (loader) ▶ libNbtAppleCarplayMain.so (HMI plugin, slot A or B) ▶ page, settings, About, boot.sh
```

Runtime directory: `/fs/ram3/nbt-cp-native` (RAM). Installed package: `/var/opt/hmi/data/rw/NbtAppleCarplayRT` (the
settings, and the slots `slot-a/` and `slot-b/`, each a complete version) and `/var/opt/hmi/data/rw/Plugins/NbtAppleCarplay`
(the loader and the manifest).

## Folders

| Folder | What is in it |
|---|---|
| `common/` | `nbt_paths.h`: every RAM file and setting path, named once. |
| `service/` | `native_service`, `accessory_window`, and the shell scripts (boot, restart, GPU watch, call audio). |
| `carplay/` | `nbt_carplay` (below) and the call audio shim. |
| `wifi/` | `nbt_wifi`: the access point on the head unit's Wi-Fi module, DHCP, the socket to `nbt_carplay`. |
| `wireless-bt/` | `nbt_iapgate`, `nbt_btlink`: iAP2 over the car's Bluetooth. |
| `controller/` | `nbt_knob`: the iDrive controller, steering wheel, car audio source and cluster lists. |
| `cluster/` | `nbt_cluster`: guidance in the instrument cluster and head-up display. |
| `video/` | `nbt_decoder`: H.264 to iDrive's screen, and the overlays. |
| `hmi/` | The iDrive plugin, its loader and `reboot/` (`nbt_reset`). |
| `platform/` | MOST/DSI client and controller decoding from NBT-AAD (PolyForm Noncommercial, notices kept). |

Build and development scripts are in
[scripts/](../scripts), the installer in [installer/](../installer).

## Programs and their sources

| Program | Sources | Start reading at |
|---|---|---|
| `native_service` | `service/nbt_native_service.c`, `service/car_guard.h` (when CarPlay may run) | Its file header: the session flow and the mode files. |
| `accessory_window` | `service/accessory_window.c` | |
| `nbt_carplay` | `carplay/` | `carplay/nbt_carplay.c` |
| `nbt_wifi` | `wifi/` | `wifi/nbt_wifi.c`, `wifi/wifi_onboard.c` |
| `nbt_iapgate`, `nbt_btlink` | `wireless-bt/` | |
| `nbt_knob` | `controller/*.cpp` + `platform/` | `controller/nbt_knob.cpp` (main), `controller/knob.hpp` |
| `nbt_cluster` | `cluster/` + `platform/` | `cluster/nbt_cluster.cpp` |
| `nbt_decoder` | `video/*.c` + FFmpeg 2.8.22 (`video/ffmpeg/`, `scripts/ffmpeg_qnx.py`) | `video/nbt_decoder.c`, `video/decoder.h` |
| `libNbtAppleCarplayMain.so` | `hmi/cp_entry_plugin.cpp`, `hmi/plugin_*.cpp`, `hmi/oe_*.cpp` | `hmi/plugin.hpp` |
| `libNbtAppleCarplay.so` | `hmi/cp_loader.c` | Picks the slot, honours the USB stick and the broken mark. |
| `libnbt_a2i_shim.so` | `carplay/nbt_a2i_shim.c` | |

The plugin links against two libraries from your own head unit (see [installer/README.md](../installer/README.md#building)); its XML,
manifest and texts come from `hmi/NbtAppleCarplay.xml`, `.manifest` and `make_cp_entry_resources.py`.

## Inside `carplay/`

| Files | Layer |
|---|---|
| `nbt_carplay.c`, `cp_util.c`, `cp_input.c`, `cp.h` | Start-up, the session, controller input; `cp.h` is the interface between the parts. |
| `cp_wifi.c`, `cp_net_lwip.c`, `lwip_port/`, `cp_mdns*.c` | The network over `nbt_wifi`'s socket, mDNS. |
| `cp_bt.c`, `cp_iap2.c`, `cp_acp.c` | iAP2 over Bluetooth, Apple's authentication chip. |
| `cp_airplay.c`, `cp_screen.c`, `cp_crypto.c` | The AirPlay receiver and the screen stream. |
| `cp_audio.c`, `cp_codec.c`, `cp_mic.c`, `cp_tel.c`, `cp_callplan.c` | Music, prompts, microphone, calls. |
| `cp_location.c`, `cp_dr.c`, `cp_loc_feed.c` | The car's GPS for the iPhone. |

## Inside `controller/`

| File | Feature |
|---|---|
| `link.cpp`, `keys.cpp`, `wheel.cpp`, `volume.cpp` | Controller keys, steering wheel, volume and radio panel. |
| `key_search.cpp` | Where the car's key is, for `native_service`. |
| `app_keys.cpp` | MEDIA / RADIO / TEL / NAV open CarPlay's apps. |
| `audio_source.cpp`, `resume.cpp`, `session_start.cpp`, `bluetooth.cpp` | The car's audio source, pause and resume, session start and end, Bluetooth audio off. |
| `car_call.cpp`, `telephone.cpp`, `voice_button.cpp`, `siri.cpp` | Calls, the car's telephone, voice control, Siri's microphone. |
| `cluster_menu.cpp`, `probe.cpp` | Cluster lists, `--probe` / `--trace`. |

## Inside `hmi/`

`cp_entry_plugin.cpp` is the CarPlay menu entry and what iDrive loads. `plugin_*.cpp` are its features (settings,
slots, calls, parking camera, car values, System page). `oe_*.cpp` take over iDrive's menu entry: find the HMI's own
classes in memory, hook them, restore them.

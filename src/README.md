# Source map

What runs on the head unit, which source files it is built from, and how the parts talk to each other. Build commands
and the QNX setup are in [DEVELOPMENT.md](https://github.com/amoghmunikote/car-docs/blob/main/nbt-android-auto/DEVELOPMENT.md).

## The processes on the NBT

```
boot.sh (scripts/car/nbt-aa-boot.sh, started by the HMI plugin 15 s after the HMI)
 ├─ native_service ............ supervisor: finds the phone, starts one session after the other
 │   ├─ accessory_window ...... keeps the stock USB stack away from the phone (whole service life)
 │   ├─ nbt_knob .............. iDrive controller (MOST, observe-only) ──▶ input.fifo
 │   ├─ nbt_decoder ........... annexb.fifo ▶ the head unit's video interface, 1280x480 (started once, kept)
 │   └─ per session:
 │       ├─ oneplus_native --switch-aa      phone ▶ Android Open Accessory mode
 │       ├─ (with decoder.off: fifo_http, decode_runner ▶ NmeCmdLine and nbt_hwvideo, the stock player path)
 │       └─ oneplus_native --capture-video  the Android Auto session:
 │             USB ▶ TLS/protocol (NBT-AAD core) ▶ H.264 ▶ annexb.fifo
 │             input.fifo ▶ key events ▶ phone
 │             navigation status ▶ nav.state, media status ▶ media.state
 │             media sound (PCM) ▶ audio.fifo
 │   └─ nbt_a2i_play .......... audio.fifo ▶ car amplifier (A2I); in iPod mode this is nbt_aa_wms (SBC sound device)
 ├─ iap.sh (iPod-over-Bluetooth mode, scripts/car/nbt-aa-iap.sh)
 │   ├─ nbt_ipod_tap .......... in front of the Bluetooth audio driver: phone counts as Apple device, sound = nbt_aa_wms
 │   └─ nbt_aa_ipod ........... Apple driver stand-in: titles, cover, length, skip keys (from media.state)
 └─ nbt_cluster ............... nav.state ▶ instrument cluster / HUD (MOST HUDTerminal): arrow, distance, street, shields
libNbtAndroidAuto.so (HMI plugin) ▶ menu entry, status page (reads /fs/ram3/nbt-aa-state), restart buttons
 └─ nbt_reset ................. "Restart NBT": diagnostic reset of the head unit through the car's gateway
```

Runtime directory: `/fs/ram3/nbt-aa-native` (RAM). Installed package: `/var/opt/hmi/data/rw/NbtAndroidAutoRT` and
`/var/opt/hmi/data/rw/Plugins/NbtAndroidAuto`.

## Programs and their sources

| Program | Sources | Notes |
|---|---|---|
| `native_service` | `session/nbt_native_service.c` | Start here: the file header explains the whole session flow and the mode files. |
| `oneplus_native` | `session/oneplus_aoa.c` (main, USB/AOA), `tls/tls_usb_probe.cpp` (TLS over USB), `session/aa_video_capture.cpp` (session glue: video queue, focus, main loop) with `aa_nav_status.cpp` (navigation -> `nav.state`), `aa_media_status.cpp` (song and cover -> `media.state`), `aa_input.cpp` (controller FIFO), `aa_audio_fifo.cpp` (sound to `nbt_a2i_play`), `aa_audio.cpp` (usb-sound), `aa_mic.cpp`, `tls/aa_cryptor_mbedtls.cpp` + the NBT-AAD core | Built with `-DNBT_AA_TLS_HANDSHAKE -DNBT_AA_CAPTURE`. |
| `nbt_decoder` | `decoder/nbt_decoder.c` (input, decoding, window), `decoder/nbt_decoder_overlay.c` (volume popup, frame-rate counter), `decoder/nbt_decoder_hw.c` + `decoder/nbt_hwdec.h` (the car's hardware decoder, `--hw`), shared state in `decoder/nbt_decoder.h`, FFmpeg 2.8.22 | GPLv3, from valinet's fork. Background: [DECODER.md](https://github.com/amoghmunikote/car-docs/blob/main/nbt-android-auto/DECODER.md). |
| `nbt_reset` | `idrive/reboot/nbt_reset.c` | GPLv3, from valinet's fork. [idrive/reboot/README.md](idrive/reboot/README.md). |
| `fifo_http` | `session/nbt_fifo_http.c` | Stock player path only (`decoder.off`). |
| `decode_runner` | `session/nbt_decode_runner.c` | Stock player path only. Explains the NmeCmdLine options and why decoding stays in software there. |
| `accessory_window` | `session/accessory_window.c` | Adapted from NBT-AAD. |
| `nbt_knob` | `car/nbt_knob.cpp` + `car/ref/` | Radio panel keys for media: `config/mfl.map`. |
| `nbt_a2i_play` | `audio/nbt_a2i_play.c` | Media sound into the amplifier (`sound.args`, `sound.nostop`). |
| `nbt_aa_wms` | `audio/nbt_aa_wms.c` | SBC encoder + sound device `/dev/wms/nbtaa` for the iPod mode. |
| `nbt_ipod_tap` | `audio/nbt_ipod_tap.c` | Filter in front of `/fs/avrcp0` (iPod mode). |
| `nbt_aa_ipod` | `audio/nbt_aa_ipod.c` | Takes `/fs/btipod`: track info and skip keys (iPod mode). |
| `nbt_bt_inject` | `audio/nbt_bt_inject.c` | Alternative: titles on the phone's normal Bluetooth entry (when the iPod mode is off, `iap.off`). |
| `nbt_hwvideo` | `car/nbt_hwvideo.cpp` + `car/ref/` | Stock player path only. Background: [HW-VIDEO-PATH.md](https://github.com/amoghmunikote/car-docs/blob/main/nbt-android-auto/HW-VIDEO-PATH.md). |
| `nbt_cluster` | `car/nbt_cluster.cpp` + `car/ref/` | 6WB cluster layout and the 6WA / head-up display layout (`hud-off` selects the 6WB one). Background: [CLUSTER-HUDTERMINAL.md](https://github.com/amoghmunikote/car-docs/blob/main/nbt-android-auto/CLUSTER-HUDTERMINAL.md), [HUD.md](https://github.com/amoghmunikote/car-docs/blob/main/nbt-android-auto/HUD.md). |
| `libNbtAndroidAuto.so` | `idrive/aa_entry_plugin.cpp`, `idrive/pdc_state.hpp`, `idrive/nbt_image_abi.hpp`, `idrive/NbtAndroidAuto.xml`, `idrive/NbtAndroidAuto.manifest`, `idrive/make_aa_entry_resources.py` | Links against two libraries from the head unit (see DEVELOPMENT.md). Also feeds the car's gear and parking-assistant state to `nbt_decoder` and watches iDrive's park display, so the picture steps aside before the reversing camera starts. |

How the sound and the iPod mode were found out: [car-docs](https://github.com/amoghmunikote/car-docs/tree/main/nbt-android-auto/), especially SOUND-WITHOUT-BLUETOOTH.md and AA-AUDIO-PLAN.md.

`car/ref/` is the MOST/DSI client and iDrive controller decoder from NBT-AAD (PolyForm Noncommercial,
notices kept in every file), adapted to this NBT.

## The Android Auto core (not in this folder)

The protocol itself (version exchange, TLS, service discovery, channels) is **NBT-AAD's `AASession`**
([Sq00ky/Supra-iDrive6-Android-Auto](https://github.com/Sq00ky/Supra-iDrive6-Android-Auto), `milestone-7/src`, commit
`41975f2`). It is compiled from that upstream checkout with these changes:

- `tls/aa_cryptor_mbedtls.cpp` replaces upstream `aa_cryptor.cpp` (Mbed TLS 3.6.7 instead of OpenSSL).
- `scripts/build/aa_session_overlay.py` applies checked edits to upstream `aa_session.cpp` (stricter phase checks, TLS errors).
- [patches/0001-nbt-aad-aa_session-byebye.patch](../patches/) adds the clean session end (`postByeBye`, ByeByeRequest /
  ByeByeResponse) that `aa_video_capture.cpp` uses.
- [patches/0002-nbt-aad-sdr_builder-pixel-aspect.patch](../patches/) adds the pixel aspect ratio for the wide picture mode.
- [patches/0003-nbt-aad-flow-control-media.patch](../patches/) adds video flow control and the frame-rate limit (the
  phone never runs ahead of the stock player), the media status channel (track info, cover) and the media keys.
- [patches/0004-nbt-aad-sdr_builder-video-fps.patch](../patches/) lets the service choose the frame rate the phone is
  asked for (60 or 30, `decoder.30fps`).

Every change to the NBT-AAD core goes into a new numbered patch here; never change the core only in the build VM.

`scripts/build/build_all.py` applies all of this automatically and builds every program (see DEVELOPMENT.md);
`scripts/build/mbedtls_legacy_time.py` patches Mbed TLS to accept the old UTCTime format of some phone certificates.

## Tests and diagnostics (VM)

- `../tests/test_*.c(pp)`: offline tests run in the QNX VM by `scripts/test/Test-QnxTls.py`,
  `scripts/test/Test-AndroidAutoCore.py` and `scripts/test/Test-AndroidAutoSession.py` (TLS in memory, a simulated phone,
  certificate formats, H.264 splitting, decoder supervision). `../tests/test_pdc_state_host.cpp` runs on a PC (the
  parking-assistant state rules; build command in the file).
- `diagnostics/usb_inventory.c`, `connection_inventory.c`, `tls_capabilities.c` (all in `diagnostics/`): read-only diagnostics used while
  exploring the head unit.
- `common/nbt_common.h`: the shared clock and the paths of the files the programs talk through.
- `idrive/check_plugin.c`: loads a plugin library in the VM to check its symbols, without starting it.
- `hello_nbt.c`: toolchain smoke test (`build.cmd`).

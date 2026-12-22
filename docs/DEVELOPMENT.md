# Development guide

This page explains how the pieces are built and how to work on the car safely. **One command builds every program of
the installed package** with the QNX SDP 6.5.0 toolchain on your PC: `python scripts/build_all.py`, and with
`--install` it also installs it on the car and reboots the head unit (see [Building everything](#building-everything)).
Built from this repository, the programs are byte-identical to the ones in installer 2026.11.10.2 (details below).

## What you need

- A Windows PC with Python 3.8+. Git is not needed: the build fetches its own (MinGit).
- The **QNX SDP 6.5.0** toolchain for Windows hosts and its license, see [The local folder](#the-local-folder).
- An NBT with SSH root access. Two libraries have to be copied **from your own NBT** for linking the plugin. They are
  BMW software: never commit or publish them.

Private files belong in `local\` and build output in `build\`; both are ignored by git.

## The local folder

`python scripts\build_all.py` checks these first; all are required. When one is missing, it prints the list (green
check: there, red cross: missing) and stops. CI takes the same files from `local.7z`, see
[Building on GitHub](#building-on-github).

| In `local\` | What |
|---|---|
| `QNX650\` | the QNX SDP 6.5.0 toolchain, unless it is installed in `C:\QNX650` |
| `qnxconfig\` | its license, unless it is installed in `C:\Program Files (x86)\QNX Software Systems` |
| `hmi-libs\libAppFramework.A.so`, `hmi-libs\libCoreFramework.A.so` | the two HMI libraries from your car |
| `password.txt` | the car's SSH password, for `--install` |

Set the SSH shortcut of [WORKFLOW.md](WORKFLOW.md#ssh-shortcut) (`%CAR%`) for the commands below, and run them in
`cmd` in the repository folder.

### The toolchain: `C:\QNX650` or `QNX650\`

1. Download [QNXSDP65.7z](https://archive.org/download/qnxsdp-65.7z/QNXSDP65.7z) and unpack it: it holds an ISO.
2. Open the ISO and run `qnxsdp-6.5.0-x86-201007091524-win32.exe`.
3. Install to `C:\QNX650`.
4. At the end the wizard may hang on a blank page: the toolchain is installed by then, close the wizard.

The build finds it in this order: the folder named in the variable `NBT_QNX650`, then `C:\QNX650`, then
`local\QNX650` (a copy of the installed folder, e.g. on a PC without the installer, and in CI):
```
robocopy C:\QNX650 local\QNX650 /E
```

### Its license: installed or `qnxconfig\`

The installer puts the license into `C:\Program Files (x86)\QNX Software Systems\license\`. `qcc` stops with "license
check failed" without it. The build finds it in this order: the folder named in `QNX_CONFIGURATION` (the folder that
contains `license\`), then `C:\Program Files (x86)\QNX Software Systems`, then `local\qnxconfig` (a copy):
```
robocopy "C:\Program Files (x86)\QNX Software Systems" local\qnxconfig /E
```

### `hmi-libs\`: the two HMI libraries from your car

1. Check that they are where the HMI loads them from:
```
%CAR% "ls -l /opt/hmi/lib/libAppFramework.A.so /opt/hmi/lib/libCoreFramework.A.so"
```
2. Make the folder:
```
mkdir local\hmi-libs
```
3. Copy both (read only on the car):
```
%CAR% "cat /opt/hmi/lib/libAppFramework.A.so" > local\hmi-libs\libAppFramework.A.so
```
```
%CAR% "cat /opt/hmi/lib/libCoreFramework.A.so" > local\hmi-libs\libCoreFramework.A.so
```

### `password.txt`: the car's SSH password

For `--install`, which installs on the car without asking. The first line is the root password, usually `ts&SK412`:
```
echo ts^&SK412>local\password.txt
```

### Fetched by the build itself

Once, into `local\`: Mbed TLS, FFmpeg (its compiled libraries are kept in `ffmpeg-lib-<key>\` and reused), yasm, the
CarPlay libraries, and MinGit 2.56.1 (`mingit-2.56.1\`: Git for Windows' portable build, used for every git call of
the build). All are pinned and checked (commit, SHA-256); nothing is installed. yasm (`yasm-1.3.0-win64.exe`) needs the
Visual C++ 2010 x64 runtime (`MSVCR100.dll`); without it the build stops with that message instead of building
`nbt_decoder` (the GitHub workflow installs it with `choco install vcredist2010`).

To compile something by hand, in `cmd` (the same variables the build sets; with the toolchain in `C:\QNX650` and the
license where the installer puts it):
```
set QNX_HOST=C:\QNX650\host\win32\x86
```
```
set QNX_TARGET=C:\QNX650\target\qnx6
```
```
set QNX_CONFIGURATION=C:\Program Files (x86)\QNX Software Systems
```
```
set PATH=%QNX_HOST%\usr\bin;%PATH%
```
```
qcc -V4.4.2,gcc_ntox86 -O2 -Wall -Wextra src\hello_nbt.c -o hello_nbt
```

## Building on GitHub

`.github/workflows/build.yml` builds everything on each push on a GitHub-hosted Windows runner (not when a push only
changes docs, Markdown or the issue and discussion templates; `installer/README.md` still counts) and uploads the
programs, the plugin resources and the build log as an artifact (the run's page, "Artifacts"). The runner fills
`local/` from one encrypted archive, `local.7z`, and runs `scripts/build_all.py`, as on a PC.

`local.7z` holds the files of [The local folder](#the-local-folder) (not in the repository; at the top of the
archive or in one folder): `QNX650\`, `qnxconfig\`, `hmi-libs\` and `password.txt`. An installed toolchain and license are copied into `local\` first (the `robocopy` lines
above). Packed in `local\` with 7-Zip into `local.7z` next to it (ignored by git), AES-encrypted, file names hidden too
(`-mhe=on`; `-p` asks for the password):

```
cd local
```
```
"C:\Program Files\7-Zip\7z.exe" a -mhe=on -p ..\local.7z QNX650 qnxconfig hmi-libs password.txt
```

Upload it where the runner can download it, e.g. as an asset of a release. To use it on a PC: extract it into
`local\` in the repository folder (7-Zip: "Extract to local\"). Repository secrets (Settings > Secrets and variables >
Actions > Secrets):

| Name | Value |
|---|---|
| `VM_ARCHIVE_URL` | where `local.7z` is downloaded from (the name is from when it held a VM disk) |
| `RES_7Z_PASSWORD` | its password |

On the default branch the workflow also publishes a release `v<date>.<run number>-<first 8 characters of the commit>`:
the Windows installer `NBT-CarPlay-Installer-<version>.exe` (one file, the payload inside; built with
`installer/build_windows.ps1`), the Python installer (`nbt_aa_installer.py`, `requirements.txt`, its README and
the `payload/` made by `installer/make_payload.py --built`) as one ZIP, and `SHA256SUMS.txt`. The description links every commit since the previous release of the workflow.
GitHub adds the source archives to every release itself.

The workflow runs on pushes and by hand ("Run workflow"), never for pull requests, so other people's code never gets
the secrets.

## Building everything

Which program is built from which files: [src/README.md](../src/README.md).

Once: fill [the local folder](#the-local-folder). Then, with the laptop on the car's ENET cable and the ignition on,
build, install on the car and reboot the head unit in one command:

```
python scripts\build_all.py --install
```

It logs in to the head unit first (root, the password from `local\password.txt`), so a wrong password or a missing
cable stops it before the build; then it builds, makes the payload, installs it as the installer does (files with the
same content are not written again) and reboots the head unit with `nbt_reset` (UDS 11 01 to the head unit's own diagnostic server). It needs paramiko 3.x
(`pip install "paramiko>=3.4,<4"`). `--car <ip>`: another head unit address (default `169.254.199.99`); `--force`:
write every file, also the unchanged ones.

Only build (no car needed):

```
python scripts\build_all.py
```

`--compare installer\payload` compares the result with an installer payload (for example unpacked from a release
ZIP); `--version` sets the start of the package version, `+CLEAN` or `+DIRTY` follows (default:
`<UTC date>-<commit>`, see [installer/README.md](../installer/README.md#for-developers)); `-j N` runs N compilers at once (default: one per
CPU). It prints how long each part took and leaves:

- `build/qnx-build-<time>/programs/` - all programs for the head unit, plus `boot.sh` / `restart.sh`
- `build/qnx-build-<time>/plugin-resources/` - plugin XML, manifest and the text/image ZIPs
- `build/qnx-build-<time>/build.log` - every compiler command and its output, with the comparison table
- `build/qnx-build-<time>/work/` - the sources as they were compiled
- `installer/payload/` - the installer payload

### Testing the menus in the BMW NBT Emulator

[BMW-NBT-Emulator](https://github.com/DAviS0d/BMW-NBT-Emulator) runs the original NBT firmware in QEMU on Windows.
With `--emulator <its folder>`, `build_all.py` puts the iDrive plugin into a copy of its native-profile image and
starts it, so the menu entry, the page, the settings and the focus handling can be tried without a car:

```
python scripts\build_all.py --emulator D:\BMW-NBT-Emulator
```

Or set the folder once (`set NBT_EMULATOR=D:\BMW-NBT-Emulator`) and pass `--emulator` alone. It works together with
`--install`. With the payload already built, `scripts\emulator.py <emulator folder>` deploys without a full build.

- The emulator has to be cloned with Git LFS (its image is otherwise a 134-byte pointer) and to have run once from
  its own `RUN_NBT.cmd` (which installs its Python requirements). Close it before building: a running emulator stops
  the deploy.
- Only the plugin goes in: the emulator has no USB, no network and no car, so the service programs are not included
  and the page shows no phone session.
- Nothing in the emulator's folder is changed (its license, PolyForm Strict, forbids that): its own tools build the
  copy into `local\emulator\native_aa.ifs`, and its viewer is started with that image. Don't publish the image.
- The plugin's log (`/fs/ram3/nbt-aa-plugin.log`) is a link to the emulator's serial port there: each line is in the
  run's `serial_com1.log` (newest `work\graphics-port\hmi-runner\runs\run-*` folder of the emulator) as soon as the
  plugin writes it, so a test can wait for a line instead of a fixed time. 45 s after the HMI starts, the listing of
  `/fs/ram3`, the slot info and the HMI's trace file are copied there too, between `NBT_AA_PLUGIN_LOG_BEGIN` /
  `NBT_AA_PLUGIN_LOG_END` and `NBT_OTF_DUMP_BEGIN` / `NBT_OTF_DUMP_END`.
- Without help the HMI creates the plugin about 2 minutes after the start (about 94 s after HmiMain3D starts). The
  cause is in the emulator (2026-12-07): HmiMain3D's thread `tHMI_Platform` (priority 11) waits on its queue with a
  timeout taken from a data item (0x1000006) that nothing provides there, so the timeout is 0 and the thread spins;
  the start thread (priority 10) got 4 ms of CPU in the first 90 s. `nbt_hmi_start` (`scripts/emulator/hmi_start.c`,
  built and started by `scripts/emulator.py` at priority 30) lowers that thread to 9 until the loader has run
  (`/fs/ram3/nbt-aa-slot-info`), then puts its priority back (left at 9 it starved later: grey main-menu entries, no
  controller). Emulator 2026-12-07: the plugin created about 10 s after HmiMain3D started (about 27 s after the
  deploy began), our page up by itself at 51 s; the main menu all white, the controller worked. Other HmiMain3D
  threads at priority 10 still keep the CPU until about 94 s, so what we start there runs at 13 (below). Supplying
  the data item as the car does would be the real fix; where it comes from is not known yet.
  Now and then `tHMI_Platform`'s name is never set (thread 15 at priority 11 without a name): `nbt_hmi_start` then
  takes the thread at priority 11 that spins (more than half of 500 ms of CPU). Until that (2026-12-07) it gave up
  after 60 s (`NBT_HMI_START ... tHMI_Platform not found`, then the thread list) and the plugin came at about 94 s as
  without it; earlier notes took those runs for "no plugin" because they did not wait so long. Not seen in a run with
  the fallback yet.
  There is no menu entry since 2026-12-06 (applicationType CarSharing): with the emulated phone the page opens by
  itself; else hold BACK (the viewer's Back button held, or Esc / Backspace held).
- The emulator runs NBT software `003_009_004`; the plugin is linked against your car's HMI libraries.
- The emulator plays the car's parts our programs talk to (`scripts\emulator.py`): nbt_knob runs there as
  native_service starts it; the iDrive controller sends its keys on MOST as the car's does
  (`scripts/emulator/ccs_controller.py`, which replaces the emulator's keyboard path), so iDrive and nbt_knob both
  get them; a CarPlay session (`/fs/ram3/nbt-aa-state`, rewritten every 2 s as native_service does:
  the plugin takes an older file as "service down" and ignores show requests). HmiMain3D's trace goes unfiltered, and
  is copied again at 260 s. nbt_knob is built with the QNX
  toolchain; its MOST client needs `libcpp.so.4`, which the emulator's image lacks: the SDK's copy is added. If
  nbt_knob does not build, only the plugin goes in. `--phone none` (on `build_all.py --emulator` or
  `scripts\emulator.py`) plays native_service without a phone instead.
- The stability notice (docs/DECODER.md) shows over iDrive's frame through an overlay in a copy of the emulator's GL
  bridge (`scripts/emulator/overlay_*.c`, built into `local\emulator\bridge\` with the emulator's Zig toolchain;
  `scripts\emulator.py --no-overlay` leaves it out); `nbt_notice` (`scripts/emulator/notice_emu.c`) draws it with
  nbt_decoder's code. Every emulator start is a version's first, so the notice always comes; with
  `set NBT_EMULATOR_SETUP=echo x > /var/opt/hmi/data/rw/NbtAndroidAutoRT/slot-a/proven;` it does not;
  `NBT_EMULATOR_NOTICE_LOOK=picture` draws it as over the phone's picture. nbt_decoder itself cannot go into the
  image: with it the image did not boot (emulator 2026-12-11, the kernel stopped at once).
  The viewer's buttons and keys hold as the car's controller does:
  the press when the mouse button or key goes down, the release when it comes up, so a long BACK can be held from the
  window. RADIO does nothing there (it is not on the controller). To drive it from a script, append
  `{"action": "press:back"}`, `"release:back"`, `"tilt_left"`, `"menu"`, ... lines to the run's
  `controller-actions.jsonl`. `"stop"` ends the run (the viewer's window stays: close it).
- In the emulator, HmiMain3D's threads run at priority 12 and keep the CPU busy: a program started at the default 10
  gets no CPU after a moment. nbt_knob, the session loop and the shells that wait to start them or to copy the logs
  are started with `on -p 13` (at 10 those shells woke only after about 94 s).
- The plugin goes in as the installer puts it (2026-12-06): the loader and the manifest in `Plugins/NbtAndroidAuto`,
  the real plugin, its XML and texts in `NbtAndroidAutoRT/slot-a`, the slot file `a`. `NBT_EMULATOR_SETUP` (shell
  commands, run right after that) sets up other cases. Emulator 2026-12-06: the loader loaded slot A; About showed the
  slots; "Reboot and use slot A" wrote the slot file; with slot B selected
  and marked, A started and About said so; with a stick file (`/fs/usb0` linked to a folder) `disable_aacp.txt` no
  plugin was loaded and iDrive ran on normally (its menus, Telephone):
```
set NBT_EMULATOR_SETUP=/boot/bin/cp -r /var/opt/hmi/data/rw/NbtAndroidAutoRT/slot-a /var/opt/hmi/data/rw/NbtAndroidAutoRT/slot-b; echo x > /var/opt/hmi/data/rw/NbtAndroidAutoRT/slot-b/unproven; echo b > /var/opt/hmi/data/rw/NbtAndroidAutoRT/slot;
```
- The head unit's own diagnostic server (`NbtDiagHuHighApp`, port 6801), which nbt_reset (Advanced > Reboot) talks
  to, does not run in the emulator. `scripts/emulator/fake_diag.c` plays it: a reset that is answered but not done.
  nbt_reset goes into slot A. A request can be made to fail once, e.g.
  `set NBT_EMULATOR_SETUP=echo silent11 > /fs/ram3/fake-diag-fail;` (the keys: `fake_diag.c`). Its lines and
  nbt_reset's output are in `serial_com1.log`. The plugin starts nbt_reset through `/bin/sh` with iDrive's
  environment; in the emulator that has `LD_PRELOAD` with the emulator's libraries for HmiMain3D, which stop any other
  program ("ldd:FATAL: Could not resolve all symbols"), so the emulator's `/bin/sh` is `scripts/emulator/sh_wrapper.c`
  (static), which drops it (the car's HmiMain3D has none) and logs each command (`SH_WRAPPER`). Emulator 2026-12-07:
  Reboot's 11 01 was accepted.
- The session's stages on the main page (`/fs/ram3/nbt-aa-step`, written by native_service and nbt_carplay) are played by the emulator too, as those programs write them (`EMULATED_STEPS` in
  `scripts/emulator.py`, one every 2 s from 36 s after the HMI start, then `ready`): the emulated phone's list by default,
  `set NBT_EMULATOR_STEPS=all` for wired and then wireless CarPlay (`none`: no
  stages, "Device connected" at once). Emulator 2026-12-07 with `all`: every stage on one or two lines in place of the
  status line, then "Device connected"; a line of 34 characters lost its start (iDrive shows the end of a label too
  long for it), so the plugin wraps at 30.

What `build_all.py` puts together and `scripts/build_qnx.py` compiles:

| Step | What |
|---|---|
| Mbed TLS 3.6.7 | release archive + `scripts/mbedtls_empty_name.py` + QNX config (no AES-NI/ASM/PadLock), static libraries |
| `native_service` | C, `-O2` |
| `accessory_window` | C, no optimisation |
| `nbt_knob`, `nbt_cluster` | C++ `-O1`, with the MOST/DSI client from `knob/ref/` |
| `nbt_decoder`, `nbt_carplay` | C, with FFmpeg, lwIP, Monocypher, libopus, FAAD2 and Mbed TLS |
| `libNbtAndroidAutoMain.so` | the iDrive plugin (in a slot): C++ shared library without exceptions/RTTI, linked against the two HMI libraries |
| `libNbtAndroidAuto.so` | the loader iDrive loads (`src/idrive/aa_loader.c`): C, `-nostdlib`, no library named; `build_qnx.py` stops if it names one or imports more than `LOADER_IMPORTS` from the libc iDrive runs on |

## Installer and release

1. `build_all.py` runs `python installer/make_payload.py <version> --built build/qnx-build-<time>` itself: it
   collects everything into `installer/payload/` and writes `manifest.json` with SHA-256 per file. (Without `--built`
   the script uses the original developer's private build folders.)
2. `installer/build_windows.ps1` builds the Windows .exe, `installer/build_mac.sh` the macOS app (on a Mac).
   paramiko must stay below 4 (the NBT only offers `ssh-rsa`).
3. Test against the VM first: the installer has hidden options `--key <ssh key>` and `--root <test dir>` to install
   below a test folder instead of the system. Then test on a car.

Release assets: the Windows .exe, the Python package ZIP (installer + payload), and SHA-256 sums.

## Working on the car

`tools/nbt_ssh_session.py` keeps one SSH session open (you type the root password in your own terminal; it is never
stored) and `tools/nbt_request.py` sends single commands or scripts through it:

```sh
python tools/nbt_ssh_session.py
python tools/nbt_request.py "tr -d '\015' | sh -s list" --input-file scripts/car-dev-leftovers.sh
```

Pin the NBT host key in `local/nbt_known_hosts` first. The NBT shell lacks many tools (`head`, `printf`, `env`,
`which`); use `sed Nq`, `echo`, `ls -R`. Logs: `sloginfo`, `/fs/ram3/nbt-aa-boot.log`, the package `logs/` folder.

### Safety rules (learned the hard way)

- Everything our code can delete, move, stop or change on the car is listed in [CAR-SAFETY.md](CAR-SAFETY.md); keep it
  current. Never delete from a directory listing on the car: its `ls` lists `.` and `..` for root (2026-12-07).
- **Never stop or restart stock processes** such as `io-nme` or `HmiMain3D`. Stop only your own processes, with SIGTERM.
- **Do not revive the WAL sprite overlay** (`experiments/wal-overlay/`): unpaced sprite uploads deadlocked the
  `WalServer` and crashed the NVIDIA driver, which restarted the head unit. Paced ones too: the trip computer box as a
  sprite (one upload a second) ended in a Fifo Parse Error on WalServer's channel (2026-11-26). The box is now
  libnmsdk's subpicture (`docs/DECODER.md`).
- **No standalone EGL experiments** on the car; one crashed it. Never copy VM-only libraries to the car.
- Write files as `.tmp`, compare, then rename. Do not blindly repeat a command whose result is unknown.
- Test new things in RAM (`/fs/ram3/...`) first; it is gone after a restart.
- If the head unit hangs: hold the power button for about 30 s to restart the iDrive.

## Open topics

See [CONTRIBUTING.md](../CONTRIBUTING.md#where-help-is-needed).

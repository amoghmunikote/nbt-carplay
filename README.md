# NBT Android Auto

Wired **Android Auto** for the **BMW NBT head unit** (iDrive 4, 2013–2016, QNX 6.5 on x86), with no extra hardware.
The phone's picture fills the whole display, you drive it with the iDrive controller, the music shows up under
Multimedia with title and cover like a built-in source, and turn-by-turn guidance appears in the instrument cluster or
the head-up display.

> **Status: community project.** Developed and tested on one car (BMW F15 with a 6WA cluster and head-up display,
> NBT) with one phone (OnePlus 7 Pro). Other cars, other NBT software levels (I-Stufen) and NBT Evo are untested.
> Features marked *experimental* are built but not yet proven in a car. Read the [disclaimer](#disclaimer) first.

🎬 [See it running in the car (Instagram video)](https://www.instagram.com/reel/DfkW1wYsB__/)

## Features

- **Android Auto over USB** with any Android phone, no phone-specific setup.
- **Sharp full-screen picture**: 1280x480, every display pixel is a phone pixel, decoded by the **car's own H.264
  decoder** (`nbt_decoder` falls back to the CPU if the car refuses hardware decoding). The phone is asked for
  60 pictures a second; the package file `decoder.30fps` asks for 30.
- **iDrive controller**: turn = rotate, tilt = D-pad, press = OK, BACK = back. MENU, MEDIA, NAV, COM and OPTION are
  handled by iDrive and leave the picture; Android Auto keeps running in the background.
- **Menu entry** *Multimedia → Android Auto*: shows the connection status, starts the service automatically after the
  HMI has booted, and brings a running session to the front.
- **Music with title and cover**: the phone's music plays through a source under Multimedia with title, artist, album,
  cover and progress (also in the cluster). Skip works from iDrive and the radio panel keys. See [Sound](#sound).
- **Turn-by-turn guidance** while the phone navigates (Google Maps, Waze):
  - **6WA cluster with head-up display** (default): arrow, distance and street in the HUD (*experimental*).
  - **6WB cluster**: arrow, distance bar, street name, road shields and lanes. Create the package file `hud-off`.
  - BMW's own navigation takes priority whenever it is guiding.
- **Exit to iDrive**: the "exit" icon on Android Auto's home screen opens iDrive's main menu (*experimental*).
- **Night mode**: maps go dark when the headlights are on, as the NBT has no day/night signal (*experimental*).
- **Parking assistant and reversing camera**: the picture steps aside as soon as iDrive opens the park display or
  reverse is engaged, and comes back as an overlay when the parking assistant closes (*experimental*).
- **Hold BACK** for 0.7 s to bring a running session to the front from any screen (*experimental*).
- **Google Assistant with the car's microphone**: hold the steering-wheel voice button for 3 seconds; a short press
  stays with BMW's voice control (*experimental*).
- **Restart buttons** on the page: *Restart Android Auto* restarts only the service and saves a diagnostic snapshot;
  *Restart NBT* restarts the head unit through the car's gateway after a confirmation.

## Sound

**Connect the phone by USB and by Bluetooth** (in any order). Android Auto's music then plays through an
"Android Auto" device under Multimedia, with title, cover and skip keys. Navigation prompts and calls use the phone's
normal Bluetooth connection. Unplugging the cable returns to the phone's own Bluetooth music.

Sound over USB without Bluetooth is available as an option (*experimental*): the package file `usb-sound` plays music,
navigation prompts and system sounds into the car's amplifier over USB (no title, cover or skip keys in this mode);
`usb-sound.f6` uses a main audio source instead of the browser source; `usb-sound.auto` picks Bluetooth or USB per
session depending on whether the phone is connected by Bluetooth.

## Settings

Settings are empty files in `/var/opt/hmi/data/rw/NbtAndroidAutoRT/` on the head unit, created or deleted over SSH.
They apply at the next start of the service (or of the head unit where noted).

| File | Effect |
|---|---|
| `decoder.30fps` | Ask the phone for 30 instead of 60 pictures a second |
| `decoder.showfps` | Show a frame-rate counter |
| `decoder.novolume` | No volume popup over the picture |
| `decoder.off` | Use the stock video player path (800x480) instead of `nbt_decoder`; for cars where the picture stays black (head unit restart) |
| `dummy.on` | Start a hidden placeholder video stream before the picture stream; for cars where the first stream shows no picture (head unit restart) |
| `hud-off` | Cluster guidance for a 6WB cluster instead of the 6WA/HUD layout |
| `hud-track.on` | Show the song title and artist in the HUD / cluster street line while not navigating |
| `cluster-off` | No guidance in the cluster or HUD |
| `hold-back-off` | Disable hold BACK |
| `park-hook.off` | Do not watch iDrive's park display; only the gear and the parking-assistant signal hide the picture |
| `usb-sound`, `usb-sound.f6`, `usb-sound.auto`, `bt-audio` | Sound path, see [Sound](#sound) (`bt-audio` forces the Bluetooth path) |
| `iap.off` | Play the sound through the phone's own Bluetooth entry instead of the "Android Auto" device under Multimedia |
| `com-call` | The COM key sends the call key to the phone |
| `disabled` | Do not start the service automatically |

## Known limitations

- **Wired only.** Wireless Android Auto is not supported. An aftermarket wireless adapter on the car's USB port has been
  reported to work in an F11, with occasional disconnects.
- **Android only.** iPhones / CarPlay are not supported.
- **Hard keys belong to iDrive.** MEDIA, NAV, COM, MAP and OPTION always open the stock screens.
- **Restart NBT** needs the address of the car's gateway; the installer finds it (Gateway field, *Search*). If it is
  not found, the page shows "Gateway not reachable" ([src/idrive/reboot/README.md](src/idrive/reboot/README.md)).
  **Never run `shutdown` on the head unit.**
- **Reversing camera**: on some cars the head unit has reset after the reversing camera while Android Auto was running.
  The current version is built to prevent this; please report it if it still happens.
- No map in the cluster: the cluster and HUD only take arrows, text and small graphics.
- Switch iDrive's split screen off (OPTION → split screen off) so the picture uses the whole display.

## Requirements

- A BMW with the **NBT** head unit (not NBT Evo, not CIC).
- **SSH root access to the NBT** and its root password, see [Getting SSH access](#getting-ssh-access).
- A laptop and an **ENET cable** (the NBT usually answers at `169.254.199.99`).
- A USB cable for the phone.

## Getting SSH access

The stock NBT does not accept SSH logins, so SSH has to be enabled once before anything can be installed.

- **FeatureInstaller** works but can take **several attempts**. The last step sometimes reports errors even though SSH
  was enabled, so try to connect (`ssh root@169.254.199.99`) before assuming it failed.
- **Alternative:** the [Enable SSH guide on Bimmerfest](https://www.bimmerfest.com/threads/enable-ssh.1495527/).
- **Root password:** given in this thread:
  [SSH access guide (supramkv.com)](https://www.supramkv.com/threads/ssh-access-guide-supra-nbtevo-headunit.24190/)
  (the thread is about the NBT Evo in the Toyota Supra).

Enabling SSH changes the head unit's configuration; as with everything here, you do it at your own risk.

If you type commands on the head unit yourself: **do not run `/sbin/shutdown`**. It can leave the head unit unable to
start until the car battery is disconnected. To restart the head unit, use *Restart NBT* on the page or in the
installer.

## Install

1. Download the installer from [Releases](../../releases): `NBT-AndroidAuto-Installer.exe` (Windows) or the macOS app.
   Or run the Python version: `pip install "paramiko>=3.4,<4"`, then `python installer/nbt_aa_installer.py` with the
   `payload/` folder from the release next to it.
2. Connect the ENET cable, switch the ignition on, enter the IP address and root password, click **Install / Update**.
3. Restart the head unit (the installer offers it, or click **Restart NBT**). The menu entry appears after the restart.
4. Plug in the phone and choose **Multimedia → Android Auto**.

The installer writes only two folders (`/var/opt/hmi/data/rw/NbtAndroidAutoRT/` and
`/var/opt/hmi/data/rw/Plugins/NbtAndroidAuto/`), verifies every file byte by byte, can uninstall them again, and never
stores your password. Details: [installer/README.md](installer/README.md).

The Windows .exe is not code-signed, so Windows 11 *Smart App Control* may block it; use the Python version in that
case. The macOS app is not notarized: open it with right-click → Open.

## Reporting problems

Click **Save diagnostic logs** in the installer and attach the ZIP to a
[bug report](../../issues/new?template=bug_report.md). Include the car model, build year, NBT software level and phone
model. Check the ZIP for anything you do not want to share publicly first.

## How it works

```
Android phone ──USB/AOA──▶ oneplus_native (Android Auto protocol, TLS) ──▶ annexb.fifo (H.264)
                                                                         ▼
                              nbt_decoder ──▶ the head unit's NVIDIA video interface (1280x480, own window)
nbt_knob    ── watches iDrive controller events (MOST, CCS) ──▶ input.fifo ──▶ keys for the phone
nbt_aa_wms, nbt_ipod_tap, nbt_aa_ipod ── the phone's sound, titles and cover as a source under Multimedia
nbt_cluster ── navigation state from the phone ──▶ instrument cluster / HUD (MOST HUDTerminal)
NbtAndroidAuto (HMI plugin) ── menu entry, status page, buttons, autostart via boot.sh
```

[src/README.md](src/README.md) maps every program on the head unit to its source files. Technical background (video
path, cluster protocol, sound, build setup) is in the
[car-docs repository](https://github.com/amoghmunikote/car-docs/tree/main/nbt-android-auto).

## Repository layout

| Path | Content |
|---|---|
| `src/session/` | Android Auto session: USB/AOA, video, sound and microphone glue, `native_service` |
| `src/tls/` | TLS over USB and the Mbed TLS backend for the NBT-AAD core |
| `src/decoder/` | `nbt_decoder`: the full-screen picture |
| `src/car/` | iDrive controller (`nbt_knob`), cluster and HUD guidance (`nbt_cluster`), stock video switch (`nbt_hwvideo`) |
| `src/audio/` | The phone's sound in the car: A2I player, Bluetooth source with titles, USB sound |
| `src/idrive/` | HMI plugin (menu entry and page) and its resources; `reboot/` = `nbt_reset` |
| `src/common/` | Shared clock and file paths |
| `src/diagnostics/` | Read-only probes of the head unit |
| `tests/` | Offline tests (QNX VM or PC) |
| `installer/` | Installer app (Python/Tk; Windows, macOS, Linux) and payload builder |
| `patches/` | Patches to the NBT-AAD core |
| `scripts/build/` | Building everything in a QNX 6.5.0 VM (`build_all.py`) |
| `scripts/car/` | Shell scripts that run on the head unit |
| `scripts/host/` | Laptop tools: SSH setup, uploads, offline inspection |
| `scripts/test/` | Test runners for the QNX VM |
| `config/`, `tools/` | Key map for the radio panel keys, SSH helpers |

## Contributing

Help is welcome, especially for more cars, phones, NBT software levels and cluster/HUD variants. Everything builds
from this repository with one command in a QNX 6.5.0 VM (`python scripts/build/build_all.py`); see
[DEVELOPMENT.md](https://github.com/amoghmunikote/car-docs/blob/main/nbt-android-auto/DEVELOPMENT.md). Contributions
are licensed like the files they change (see [License](#license)). Compatibility reports, working or not, help too:
use the [car report](../../issues/new?template=car_report.md) template.

## Support and contact

If this project is useful to you, donations are welcome via **PayPal** to **androidauto.nbt@proton.me**. The same
address is the place for questions and suggestions.

## Credits

- **Valentin Radu** ([valinet/nbt-aacp](https://github.com/valinet/nbt-aacp)): `nbt_decoder` (the full-screen picture
  and hardware decoding), `nbt_reset` (restarting the head unit), night mode, the parking assistant, hold BACK, the
  car microphone, and many findings about iDrive this project relies on. He also allowed this project to ship his
  programs in its releases. Thank you, Valentin!
- **Kammelleon** and **ghreyy59** (via valinet/nbt-aacp): hiding the picture in time for the reversing camera.
- **NBT-AAD** by nanaisu and its contributors
  ([Sq00ky/Supra-iDrive6-Android-Auto](https://github.com/Sq00ky/Supra-iDrive6-Android-Auto)): the Android Auto
  protocol core and the controller code. Without NBT-AAD this project would not exist.
- Everyone who tests, reports and explains things in the issues.

## License

- **The code written for this project** is licensed under the
  [GNU General Public License version 3](LICENSE-GPL-3.0.txt) (`GPL-3.0-only`), with the additional permission below.
- **Valentin Radu's programs** (`nbt_decoder`, `nbt_reset`; Copyright (C) 2026 Valentin Radu) are `GPL-3.0-only` with
  the same additional permission. Releases carry the GPL text next to them; their complete source is this repository.
- **DejaVu Sans** glyph data in `src/decoder/nbt_panel_font.h`: Bitstream Vera Fonts license, Copyright (c) 2003 by
  Bitstream, Inc.; DejaVu changes are in the public domain ([license](https://dejavu-fonts.github.io/License.html)).
- **The NBT-AAD parts** are under the
  [PolyForm Noncommercial License 1.0.0](https://polyformproject.org/licenses/noncommercial/1.0.0/).
- **Releases (installer and payload)** contain NBT-AAD code and are distributed under the PolyForm Noncommercial
  License: free for private and other noncommercial use, **no commercial use** (for example selling it, or selling
  cars or head units with it pre-installed). The GPL programs inside keep the GPL.

**Additional permission under GNU GPL version 3 section 7:** If you modify this program, or any covered work, by
linking or combining it with (a) NBT-AAD (<https://github.com/Sq00ky/Supra-iDrive6-Android-Auto>) or the files of this
repository that are under the PolyForm Noncommercial License 1.0.0, or (b) the libraries of the BMW NBT head unit (its
operating system, its HMI framework and its multimedia and window libraries, and the libraries they use), containing
parts covered by the terms of their own licenses, the licensors of this program grant you additional permission to
convey the resulting work. Corresponding Source for a non-source form of such a combination shall not include the
source code for the parts of the head unit's libraries. The parts under the PolyForm Noncommercial License keep that
license, so a work that contains them may only be used and conveyed for noncommercial purposes.

Required Notice: Copyright (c) 2026 Valentin Radu <valentin.radu@valinet.ro>

Required Notice: Copyright (c) 2026 nanaisu - NBT-AAD (https://github.com/Sq00ky/Supra-iDrive6-Android-Auto)

## Disclaimer

This is an unofficial hobby project. It is not affiliated with, endorsed by or connected to BMW AG, Google LLC or
Harman. BMW, iDrive and Android Auto are trademarks of their respective owners.

You modify your car's head unit **at your own risk**. There is no warranty of any kind; the authors are not liable for
damage to your car, head unit, phone or anything else, or for warranty claims you may lose. Do not operate the phone or
the system while driving in a way that distracts you; follow your local traffic laws.

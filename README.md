# NBT CarPlay

[![License](https://img.shields.io/badge/license-PolyForm%20Noncommercial%20%2B%20GPL--3.0-blue)](LICENSE)

CarPlay on the original BMW NBT, iDrive 4 (F-series, 2013–2016). Plug the phone into the car's USB port and it
shows up on the iDrive screen, with sound through the car's speakers and the iDrive controller to drive it.

[![Install](https://img.shields.io/badge/Install-2ea44f?style=for-the-badge&logo=githubactions&logoColor=white)](#install)

## Features

| | |
|---|---|
| **Phones** | iPhone, over a USB cable, or wirelessly with a TP-Link TL-WN725N stick (this branch, not yet tried in a car) |
| **Picture** | Full screen, 1280×480, up to 60 fps |
| **Opening it** | <kbd>MENU</kbd> → **Multimedia** → **Apple CarPlay** |
| **iDrive controller** | Controls the phone. <kbd>MENU</kbd> goes back to iDrive |
| **Buttons while CarPlay is open** | <kbd>MEDIA</kbd> and <kbd>RADIO</kbd>: Now Playing (elsewhere <kbd>RADIO</kbd> is the radio, as usual). <kbd>TEL</kbd>: Phone. <kbd>NAV</kbd>: Maps. <kbd>OPTION</kbd>: the option panel with **Settings** |
| **Steering wheel** | Skip and pause tracks |
| **Instrument cluster and head-up display** | The phone's navigation in the 6WB and 6WA clusters and the head-up display, with the car navigation's own arrow shapes, roundabout exit numbers, lanes and distance. It needs the shape files of the head unit's navigation, or no arrow is shown. Not tried in this fork in a car |
| **Voice assistant** | With CarPlay on screen, press the voice button for Siri; elsewhere it is BMW's voice control |
| **Volume** | A compact bar at the top of the picture with the level in percent. **Show volume changes in CarPlay** in **Settings** turns it off. Not tried in a car |
| **Mute** | The radio's on / off button also pauses the phone; pressing it again plays on. Not tried in a car |
| **Sound** | Music and navigation through the car's speakers. CarPlay music reaches the amplifier unchanged (44.1 kHz, bit for bit at 0 dB gain); everything else goes through a high-quality resampler |
| **Calls** | A call pauses the music and resumes it afterwards |
| **Night mode** | Dark maps with the headlights on |
| **Car GPS** | Off by default (**Settings** → **Advanced** → **Use the car's GPS in CarPlay**, then reboot). The iPhone gets the car's position and speed, and estimates from the wheels and turn rate where there is no GPS signal. Not tried in this fork in a car |
| **Parking sensors** | Steps aside for the parking view and comes back after |
| **Reconnecting** | Comes back by itself after unplugging the phone or restarting the car |

## Wireless CarPlay (not yet tried in a car)

Needs a TP-Link TL-WN725N (USB ID `0bda:8179`, 2.4 GHz). Plug it into the car's USB port and pair the iPhone with the car's
Bluetooth as for calls. With the stick in and no iPhone on a cable, the head unit makes a Wi-Fi network, hands the iPhone
its name and password over Bluetooth and starts CarPlay. There is no menu for it yet: any paired iPhone is used.
`touch /var/opt/hmi/data/rw/NbtAppleCarplayRT/wireless.off` ignores the stick. Logs: `wifi.log`, `btlink.log`,
`iapgate.log`, `carplay-N.log`.

The wireless program (`src/carplay-wireless/`), `src/wireless-bt/` and the access point (`src/wifi/`) come from
[nbt-aacp](https://github.com/valinet/nbt-aacp) (branch `next`, a2c385d) and
[nbt-wifi-8188eu](https://github.com/amoghmunikote/nbt-wifi-8188eu). Wired CarPlay does not use them.

## Install

> [!CAUTION]
> Only for the original NBT (iDrive 4). **Not** for CIC (iDrive 3), NBT Evo (iDrive 5 and 6), EntryNav or later
> iDrive generations.
>
> **Check which unit you have:** <kbd>MENU</kbd> → Navigation → press <kbd>OPTION</kbd> → scroll to the bottom → **Navigation system
> version**. The map name has to contain **NEXT**, for example `Road Map EUROPE EAST NEXT 2025` (region and year don't
> matter). In coding tools the unit should show up as **HU_NBT**.

> [!WARNING]
> Experimental software that modifies the vehicle's head unit. Installation or use may cause an inoperable head unit,
> unexpected restarts, or loss of other functionality. You use it at your own risk.
>
> **Never run `/sbin/shutdown` on the head unit:** it locks the unit at boot until the car's battery is disconnected.

### Requirements (before you start)

- [ ] **BMW with the original NBT**: a map name with **NEXT** and **HU_NBT** in coding tools (see the caution box above). CIC,
  NBT Evo and EntryNav are not supported.
- [ ] **REMOTE_HMI and TERMINAL_UI turned on in the HU_NBT coding.** The CarPlay page runs as a TerminalUI
  page inside iDrive's remote HMI, so without these two iDrive won't load it and nothing shows up. You can code them
  with E-Sys or any other coding tool.
- [ ] **A Windows laptop.** Other systems can use the Python version of the installer.
- [ ] **An ENET cable** from the laptop to the OBD port, with the ignition on.
  - The NBT is normally at `169.254.199.99`.
  - Sometimes it isn't there, for example after the head unit restarted and the gateway didn't answer. In that case
    the NBT picks another `169.254.x.x` address for itself.
  - SSH normally answers on port `22`. If you unlocked it with a USB file made by HU Tool, it's on port `31`
    instead: enter `31` in the installer's **Port** field.
- [ ] **SSH root access to the NBT.** The stock unit doesn't allow it, so you need to unlock it once, for example with
  FeatureInstaller and a feature code (FC), or through the debug serial port
  ([upstream's guide](https://github.com/valinet/nbt-aacp/blob/main/docs/SSH-ACCESS-SERIAL.md)).
- [ ] **A good quality USB cable that carries data**, plugged into the NBT's own USB port.

### Steps

1. **Build the installer** from this repository ([how](installer/README.md#building)).
2. **Connect the laptop** with the ENET cable and turn the ignition on.
   - Make sure the car's battery is well charged first; if it's low, don't start. The install usually takes a few
     minutes. A battery charger or power supply isn't required, but use one if you have it.
3. **Run the installer** and fill in the window:
   - **NBT IP address**: `169.254.199.99` is already there. Change it only if your NBT answers at another address.
   - **Port**: `22`, or `31` if you unlocked SSH with HU Tool.
   - **User**: `root`. Leave it.
   - **Password**: the NBT's root password.
   - **Slot**: leave it on *the one not running (default)*.
4. **Click Install / Update** and wait. Every file shows up as `write` (copied) or `same` (already there). It's done
   when the last line says **Done. Now restart iDrive …**
   - If it stops with an error while copying (`Read-back mismatch`, `Command failed`, `Timeout`), click
     **Install / Update** again. It carries on where it stopped.
   - Any other error: the message says what is wrong. **Save diagnostic logs** collects the details.
5. **Restart the head unit** with **Reboot head unit** in the installer. Holding the power button for 30–60 seconds
   also works, but not on every unit.
   - A new version is **not** checked for stability. If it makes iDrive crash at start, it is loaded again every
     time: keep a USB stick with a file `disable_carplay.txt` at hand, which switches this project off.
6. **Plug in your phone and wait.** The CarPlay screen opens and shows on two lines what it's doing,
   for example *waiting for the iPhone on USB* or *Tap Trust on the iPhone*. It's done when the phone's screen shows
   up. If the CarPlay screen isn't there, open it from <kbd>MENU</kbd> → **Multimedia** → **Apple CarPlay**.
   - The **first** connection can take up to **3 minutes**: the NBT makes its security keys once, and an iPhone asks
     whether to **Trust** the car (tap Trust and enter your code). After that it usually connects in 10–30 seconds.
   - Keep the phone unlocked, and don't unplug or replug the cable while it's connecting, or it has to start over.
   - Later, open it from <kbd>MENU</kbd> → **Multimedia** → **Apple CarPlay**.

**Updating:** build the new version and run its installer the same way. Your settings stay.

**Removing:** click **Uninstall**, then restart the head unit.

## Logs

Click **Save diagnostic logs** in the installer: it downloads them as a zip. This fork has GitHub Issues and
Discussions turned off.

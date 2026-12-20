# NBT Android Auto Installer

Installs Android Auto on a BMW NBT head unit (QNX). Afterwards **Multimedia** has an **Android Auto** entry. The
installer only needs SSH access to the NBT: its IP address and the root password. The password is never stored.

The installer's language follows the computer's language (German or English).

## Before you start: enable SSH

The stock NBT does not accept SSH logins, so SSH has to be enabled once.

- **FeatureInstaller** works but can take **several attempts**. The last step sometimes reports **errors even though
  SSH was enabled**, so test the connection afterwards, e.g. `ssh root@169.254.199.99`.
- **Root password:** given in this thread:
  [SSH access guide (supramkv.com)](https://www.supramkv.com/threads/ssh-access-guide-supra-nbtevo-headunit.24190/)
  (the thread is about the NBT Evo in the Toyota Supra).

Enabling SSH changes the head unit's configuration; as with everything here, you do it at your own risk.

## Usage

1. Connect the laptop to the car with an ENET cable and switch the ignition on. The NBT usually answers at
   `169.254.199.99`.
2. Start the installer:
   - Windows: `NBT-AndroidAuto-Installer.exe`
   - macOS: `NBT-AndroidAuto-Installer.app`. Open it the first time with right-click → Open (the app is not notarized).
3. Enter the IP address and password, then click **Install / Update**.
4. Restart the NBT: answer the installer's question with yes, or click **Restart NBT**. The menu entry appears after
   the restart.
5. Plug in the phone by USB and choose **Multimedia → Android Auto**.
6. For sound, also connect the phone to the car by Bluetooth (in any order).

## Buttons

- **Install / Update** writes the package and checks every file.
- **Uninstall** removes exactly the two installed folders.
- **Save diagnostic logs** downloads the logs, the software version and the NBT's clock as a ZIP for bug reports.
- **Restart NBT** sends the same restart as the button on the Android Auto page (the package must be installed).
- **Gateway** / **Search**: *Restart NBT* goes through the car's gateway. *Search* finds the gateway and fills in its
  address; if the field is empty, the installer searches by itself during installation. If nothing is found, the log
  window says so and the page shows "Gateway not reachable". Then enter the gateway's IP address by hand (shown by
  ISTA, E-Sys or the SSH patcher, for example) and install again. An address entered here replaces the stored one.
- **Credits / licenses** shows who wrote which part and under which license.

## What gets written to the NBT

| Location | Content |
|---|---|
| `/var/opt/hmi/data/rw/NbtAndroidAutoRT/` | The service and its programs (session, picture `nbt_decoder`, controller, cluster/HUD guidance, sound, restart `nbt_reset` with the `gateway` file), key map `mfl.map`, certificates, `boot.sh`, `restart.sh`, settings files, `logs/`, `journal/`, `snapshots/` |
| `/var/opt/hmi/data/rw/Plugins/NbtAndroidAuto/` | The iDrive plugin (menu entry and page) |

Each file is first written as `.tmp`, read back, compared byte by byte and only then renamed. Known leftovers of
older versions are removed from the package folder. No other system files are changed.

Settings files (for example `decoder.30fps` or `hud-off`) are described in the main [README](../README.md#settings).

## Without the packaged app (Windows, macOS, Linux)

```
pip3 install "paramiko>=3.4,<4"   # paramiko 4+ no longer supports the NBT's old ssh-rsa
python3 nbt_aa_installer.py                  # window
python3 nbt_aa_installer.py --cli install    # terminal (also: uninstall, logs, restart, credits)
```

The `payload/` folder must be next to the script.

## For developers

- `python installer/make_payload.py <version> --built <build dir>` collects the built files into `installer/payload/`
  with a `manifest.json` holding the SHA-256 of every file. The folder is not checked in.
- `installer/build_windows.ps1` builds the Windows .exe; `installer/build_mac.sh` builds the macOS app on a Mac.
- For tests in a QNX VM there are hidden options: `--key <ssh key>` and `--root <test directory>` install below a test
  folder instead of into the system.

## Credits and licenses

- The full-screen picture with hardware decoding (`nbt_decoder`) and the head unit restart (`nbt_reset`) are by
  **Valentin Radu** ([valinet/nbt-aacp](https://github.com/valinet/nbt-aacp)), under the GPL version 3. The payload
  carries the license text (`LICENSE-GPL-3.0.txt`) next to them.
- The Android Auto core and the controller code come from **NBT-AAD** by nanaisu.

Release files are under the PolyForm Noncommercial License 1.0.0 (no commercial use); the GPL programs inside keep the
GPL. Source:
<https://github.com/amoghmunikote/nbt-android-auto>.

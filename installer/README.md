# NBT CarPlay installer

Installs CarPlay on an original BMW NBT (QNX, coded with REMOTE_HMI and TERMINALUI active).
Afterwards CarPlay is in <kbd>MENU</kbd> → **Multimedia** → **Apple CarPlay** (in place of BMW's Online Entertainment
row). The installer only needs SSH access to the NBT: IP address and root password. The password
is not stored anywhere. Its window is in German or English, following the computer's language.

## First: SSH access

The stock NBT does not accept SSH logins, so SSH has to be unlocked once:

- with **FeatureInstaller**. It can take several attempts, and the last step sometimes reports errors although SSH
  works: test the connection afterwards, e.g. `ssh root@169.254.199.99`;
- or yourself through the debug serial port: [upstream's guide](https://github.com/valinet/nbt-aacp/blob/main/docs/SSH-ACCESS-SERIAL.md).

The root password is given in this forum thread (about the NBT Evo in the Toyota Supra):
[SSH access guide (supramkv.com)](https://www.supramkv.com/threads/ssh-access-guide-supra-nbtevo-headunit.24190/).

Unlocking SSH changes the head unit's configuration. Like everything here, you do it at your own risk.

## Use

1. Connect the laptop to the car with the ENET cable, ignition on. The NBT usually answers at `169.254.199.99`.
2. Start the installer you [built](#building):
   - Windows: `NBT-CarPlay-Installer.exe`
   - macOS: `NBT-CarPlay-Installer.app`; the first time open it with right-click → Open (the app is not signed).
3. Enter the IP address and the password, click **Install / Update**.
4. Restart iDrive — click **Reboot head unit** or hold the power button for about 30 s.
5. Plug the TP-Link stick into the car's USB port and pair the iPhone with the car's Bluetooth: CarPlay comes up by itself with the ignition on; later open it from <kbd>MENU</kbd> → **Multimedia** → **Apple CarPlay**.

**Update:** run the installer of the new build the same way; settings are kept. **Uninstall** removes exactly the
two installed folders. **Save diagnostic logs** downloads the logs as a zip, e.g. for a bug report.

## Slots and the USB stick

The NBT keeps two complete versions, **slot A** and **slot B**. An install goes into the slot that is not running, so
the version you had stays next to it; the **Slot** field (`--slot a` / `--slot b` on the command line) chooses one,
e.g. to keep a version you trust in A and try new ones in B. The new slot is used from the next start of iDrive.
iDrive's **Settings > About** shows the version in each slot and which one is in use, and switches to the other one
with **Reboot and use slot B** (or A).

A slot the installer did not finish writing is not started: the other slot is started instead, or nothing. A version
that is installed completely is not checked for stability: if it crashes iDrive at start, it is loaded again each time.
Use the stick below, or switch to the other slot.

If iDrive does not come up properly, a **USB stick** (FAT32) switches this project off without a laptop: put a file
named `disable_carplay.txt` at its root (its content does not matter; Windows Explorer, when it hides extensions, shows it
as `disable_carplay`), plug the stick into the car's USB port and restart iDrive. While the stick is in, nothing of this
project is loaded (no page, no service), whatever else is set. The stick is only looked at, never written to. Take it
out and restart: everything is as before. Not tried in the car yet: whether the NBT has mounted the stick
(`/fs/usb0`) by the time iDrive loads the plugin.

## What is written to the NBT

| Folder | Content |
|---|---|
| `/var/opt/hmi/data/rw/NbtAppleCarplayRT/` | Settings files, CarPlay pairing (`carplay/`), `logs/`, `snapshots/`, the slot file `slot`, and the two slots `slot-a/` and `slot-b/`: each a complete version (the iDrive plugin and its pages, `boot.sh`, the programs) and the car's icon for CarPlay |
| `/var/opt/hmi/data/rw/Plugins/NbtAppleCarplay/` | The small loader iDrive loads, which loads the plugin of a slot, and its manifest |

Every file is written as `.tmp` first, read back, compared byte by byte and only then renamed. The slot being written
is marked first and only named in the slot file once it is complete, so a lost connection never leaves a half
version in use; the loader and the manifest are swapped in together. No other system file is changed. In memory only,
gone at the next reboot: the loader's link `/fs/ram3/nbt-cp-slot` to the running slot; at every boot `boot.sh` links the CarPlay call library as the car's
hands-free engine's `/opt/speech/lib/liba2i_client.so` (process manager link; only while **Always keep telephone
connected via Bluetooth \*** is ticked in iDrive's Advanced settings; it is unticked by default), and the service keeps
its state in `/fs/ram3` and `/dev/shmem`. After **Uninstall**, reboot the head unit: the hands-free engine keeps the
library loaded until then (it only passes the car's audio through while no CarPlay call runs).

## Without the app (Windows, macOS, Linux)

```
pip3 install "paramiko>=3.4,<4"
python3 nbt_cp_installer.py
python3 nbt_cp_installer.py --cli install
```

The first line installs paramiko (version 4 no longer supports the NBT's old `ssh-rsa`), the second opens the window,
the third installs from the terminal (`--slot a` / `--slot b` the slot);
`--cli reboot` reboots the head unit (over SSH via `nbt_reset`, if no password is given or `nbt_reset` is not installed yet, it falls back to a direct HSFZ UDS 11 01 reset over ENET). The `payload/` folder must be next to the script.

## Building

You need:

- the QNX SDP 6.5.0 toolchain, in `C:\QNX650` or `local\QNX650\`, and its license (installed, or `local\qnxconfig\`);
- `libAppFramework.A.so` and `libCoreFramework.A.so`, copied from `/opt/hmi/lib` on your own head unit into
  `local\hmi-libs\`. Without the real ones, do not trust the iDrive plugin;
- Python 3.8 or later, and for the installer app a virtual environment with PyInstaller and paramiko.

Then:

```
python scripts/build_all.py
python -m venv build\installer-venv
build\installer-venv\Scripts\python -m pip install pyinstaller "paramiko>=3.4,<4"
installer\build_windows.ps1
```

The first line builds every program and collects them into `installer/payload/`; the last one makes
`installer\dist\NBT-CarPlay-Installer.exe`. On a Mac, copy `installer/payload` over and run `installer/build_mac.sh`.
`build_all.py --install` puts the build on the car and restarts the head unit instead (root password in
`local\password.txt`). Which source file becomes which program: [src/README.md](../src/README.md).

## For developers

- `python installer/make_payload.py [version]` collects the build's files into `installer/payload/`, with
  `manifest.json` (SHA-256 per file): `slot/` the files of a slot (target `{slot}/<name>`), `plugin/` the loader and
  the manifest, `rt/` the files both slots share. The folder is not checked in.
- The package version, which the installer writes into the slot (`version`) and Settings > About shows, is named as
  the GitHub builds name it: `2026.12.07.17-b345a1ff` there (UTC date, run number, 8 characters of the commit),
  `2026.12.07-b345a1ff` from a build here; then `+CLEAN` when the working tree had no change and the commit is on
  GitHub, else `+DIRTY` (modified or new files, or commits not pushed yet). `make_payload.py` without a version
  makes it so; `build_all.py` makes it before it builds.
- For tests in a QNX VM there are hidden options `--key <ssh-key>` and `--root <test folder>`, which install below a
  test folder instead of the system.

"""Build every program of the installed package from this repository with the QNX SDP 6.5.0 toolchain in local/QNX650.

What it does:
  0. checks the files it needs in local/ (scripts/local_setup.py prints the list when one is missing)
  1. downloads Mbed TLS 3.6.7 once (SHA-256 checked, cached in local/), applies the empty-name patch and the QNX
     configuration; clones FFmpeg n2.8.22 once into local/ for nbt_decoder (files SHA-256 checked, see
     scripts/ffmpeg_qnx.py) and assembles its assembly with yasm 1.3.0 (downloaded once on Windows); clones lwIP
     2.2.1, Monocypher 4.0.2, libopus 1.5.2 and FAAD2 2.11.2 once into local/ for nbt_carplay (commits checked,
     see scripts/carplay_deps.py)
  2. puts all of it with src/ into build/qnx-build-<time>/work/ and compiles it there (scripts/build_qnx.py)
  3. writes the programs to build/qnx-build-<time>/programs/ and creates the plugin's text/image files
  4. optionally compares the result with an installer payload (byte by byte, also with symbols stripped)
  5. makes the installer payload (installer/make_payload.py)
  6. with --install: installs the payload on the car and reboots the head unit (installer/nbt_aa_installer.py; the
     root password comes from local/password.txt, checked at the start, so the rest runs unattended)
  7. with --emulator <folder>: starts the BMW NBT Emulator (github.com/DAviS0d/BMW-NBT-Emulator) with the plugin in
     its image, to test the menus without a car (scripts/emulator.py)

Requirements: Python 3.8+; --install also paramiko 3.x. On Linux / macOS git on PATH (on Windows the build fetches
its own git, MinGit).
Examples:
  python scripts/build_all.py --install
  python scripts/build_all.py --emulator D:\\BMW-NBT-Emulator
  python scripts/build_all.py --compare installer/payload
"""
import argparse
import hashlib
import os
import re
import shutil
import subprocess
import sys
import tarfile
import time
import urllib.request
from pathlib import Path

import build_qnx
import emulator
import local_setup
from carplay_deps import add_carplay_deps
from ffmpeg_qnx import add_ffmpeg
from mbedtls_empty_name import patch_x509_empty_name

ROOT = Path(__file__).resolve().parents[1]
MBEDTLS_VERSION = "3.6.7"
MBEDTLS_SHA256 = "a7e8bcbec0e6f761b4af24f25677626b35f762f68eef79c08677a363212d11f6"
MBEDTLS_URL = ("https://github.com/Mbed-TLS/mbedtls/releases/download/mbedtls-%s/mbedtls-%s.tar.bz2"
               % (MBEDTLS_VERSION, MBEDTLS_VERSION))
# Mbed TLS options the QNX 6.5 gcc 4.4 cannot build
MBEDTLS_DISABLED = ["MBEDTLS_AESNI_C", "MBEDTLS_HAVE_ASM", "MBEDTLS_PADLOCK_C"]
# payload binaries built here (installer/payload/<name>)
PROGRAMS = {"native_service": "slot", "accessory_window": "slot", "nbt_knob": "slot", "nbt_cluster": "slot",
            "libNbtAndroidAuto.so": "plugin", "libNbtAndroidAutoMain.so": "slot", "nbt_reset": "slot", "nbt_key": "test",
            "nbt_a2i_beep": "test", "nbt_decoder": "slot", "nbt_carplay_probe": "test",
            "nbt_carplay": "slot", "libnbt_a2i_shim.so": "slot"}

def git(*args, cwd=None):
    return subprocess.run(["git", *args], cwd=cwd, check=True, stdout=subprocess.PIPE).stdout.decode().strip()


class Stage:
    """The work folder the toolchain compiles in: add(name, data) writes work/<name>."""

    def __init__(self, folder):
        self.folder = folder

    def add(self, name, data, mode=None):
        path = self.folder / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(data)


def text(path):
    return path.read_bytes().replace(b"\r\n", b"\n")


def add_mbedtls(archive):
    cache = ROOT / "local" / ("mbedtls-%s.tar.bz2" % MBEDTLS_VERSION)
    cache.parent.mkdir(exist_ok=True)
    if not cache.exists():
        print("downloading", MBEDTLS_URL)
        urllib.request.urlretrieve(MBEDTLS_URL, cache)
    if hashlib.sha256(cache.read_bytes()).hexdigest() != MBEDTLS_SHA256:
        raise SystemExit("Mbed TLS archive: SHA-256 mismatch (%s)" % cache)
    top = "mbedtls-" + MBEDTLS_VERSION
    with tarfile.open(cache) as source:
        for item in source:
            path = Path(item.name)
            if path.is_absolute() or ".." in path.parts or path.parts[0] != top:
                raise SystemExit("Mbed TLS archive: unexpected path " + item.name)
            if not item.isfile():
                continue
            data = source.extractfile(item).read()
            if item.name == top + "/library/x509.c":
                data = patch_x509_empty_name(data.decode()).encode()
            if item.name.endswith("/include/mbedtls/mbedtls_config.h"):
                config = data.decode()
                for option in MBEDTLS_DISABLED:
                    config, count = re.subn(r"^#define " + option + r"\s*$", "/* QNX GCC 4.4: disabled " + option + " */",
                                            config, flags=re.M)
                    if count != 1:
                        raise SystemExit("Mbed TLS config: expected exactly one " + option)
                data = config.encode()
            archive.add(item.name, data, 0o700 if item.mode & 0o100 else 0o600)


def add_repo_sources(archive):
    for folder in ("src/android_auto", "src/idrive", "src/carplay"):
        for path in sorted((ROOT / folder).rglob("*")):
            if path.is_file() and path.suffix in (".c", ".cpp", ".h", ".hpp"):
                archive.add(path.relative_to(ROOT).as_posix(), text(path))


def add_expected(archive, payload):
    for name, folder in PROGRAMS.items():
        path = payload / folder / name
        if path.is_file():
            archive.add("expected/" + name, path.read_bytes())


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--compare", type=Path, help="installer payload folder to compare with (e.g. installer/payload)")
    parser.add_argument("--version", help="the start of the package version, +CLEAN or +DIRTY follows (default: "
                                          "<UTC date>-<commit>; installer/make_payload.py build_version())")
    parser.add_argument("-j", "--jobs", type=int, help="compiler runs at once (default: one per CPU)")
    parser.add_argument("--install", action="store_true",
                        help="then install the payload on the car and reboot the head unit")
    parser.add_argument("--car", default="169.254.199.99", help="--install: the head unit's IP address")
    parser.add_argument("--slot", type=str.lower, choices=["a", "b"],
                        help="--install: into this slot (default: the one not running; the other keeps its version)")
    parser.add_argument("--force", action="store_true", help="--install: write every file, also the unchanged ones")
    parser.add_argument("--dry-run", action="store_true",
                        help="--install: send only the commands that read and print the others; no reboot")
    parser.add_argument("--emulator", type=Path, nargs="?", const=os.environ.get("NBT_EMULATOR"),
                        help="then start the BMW NBT Emulator in this folder (default: NBT_EMULATOR) with the plugin, "
                             "to test the menus (scripts/emulator.py)")
    parser.add_argument("--phone", choices=emulator.PHONES,
                        help="--emulator: the phone session it plays (default carplay; none = no phone connected)")
    args = parser.parse_args()
    started = time.monotonic()

    if (ROOT / ".local").is_dir() and not local_setup.LOCAL.exists():
        raise SystemExit("the private files folder is called local now (it was .local): ren .local local")
    if not local_setup.checklist():
        raise SystemExit("missing files in local (above): nothing built")
    if "--emulator" in sys.argv[1:] and not args.emulator:
        raise SystemExit("--emulator: give the emulator's folder, or set NBT_EMULATOR to it")
    if args.emulator:
        emulator.check(args.emulator.resolve())
    car = car_login(args.car) if args.install else None
    local_setup.use_mingit()
    # before the build: +CLEAN / +DIRTY describe the sources it starts from
    sys.path.insert(0, str(ROOT / "installer"))
    from make_payload import build_version
    version = build_version(args.version)
    print("package version", version)
    out = build(args.compare, args.jobs)
    subprocess.run([sys.executable, str(ROOT / "installer/make_payload.py"), version, "--built", str(out)],
                   check=True)
    if car:
        install_on_car(*car, force=args.force, dry_run=args.dry_run, slot=args.slot)
    if args.emulator:
        emulator.deploy(args.emulator, ROOT / "installer/payload", local_setup.LOCAL / "emulator",
                        phone=args.phone)
    print("done in", build_qnx.duration(time.monotonic() - started))
    return 0


def installer():
    sys.path.insert(0, str(ROOT / "installer"))
    import nbt_aa_installer
    return nbt_aa_installer


def car_login(host):
    """The head unit's root password from local/password.txt (first line), checked by logging in once before the
    build, so the build runs unattended."""
    tool = installer()
    if tool.paramiko is None:
        raise SystemExit('--install needs paramiko: pip install "paramiko>=3.4,<4"')
    lines = local_setup.PASSWORD.read_text(encoding="utf-8-sig").splitlines()
    password = lines[0] if lines else ""
    try:
        tool.Nbt(host, 22, "root", password=password).close()
    except tool.InstallError as error:
        raise SystemExit("head unit: %s" % error)
    return host, password


def install_on_car(host, password, force=False, dry_run=False, slot=None):
    """The fresh installer/payload onto the car (as installer --cli install), then the reboot. dry_run: only the
    commands that read are sent, the others printed, no reboot (the installer's safety net, user 2026-12-07)."""
    tool = installer()
    try:
        nbt = tool.Nbt(host, 22, "root", password=password, dry_run=dry_run)
        try:
            if dry_run:
                print("DRY RUN: only commands that read are sent; everything else is printed")
            tool.install(nbt, print, force=force, slot=slot)
            if dry_run:
                print("  dry run, no reboot")
            else:
                tool.reboot(nbt, print)
        finally:
            nbt.close()
    except tool.InstallError as error:
        raise SystemExit("head unit: %s" % error)


def build(compare, jobs=None):
    """Stage everything in build/qnx-build-<time>/work and compile it there; returns build/qnx-build-<time>."""
    run_id = "qnx-build-" + time.strftime("%Y%m%dT%H%M%S")
    out = ROOT / "build" / run_id
    work = out / "work"
    work.mkdir(parents=True)
    stage = Stage(work)
    add_mbedtls(stage)
    add_repo_sources(stage)
    try:
        add_ffmpeg(stage)   # FFmpeg for nbt_decoder; without it the other programs are still built
    except (OSError, subprocess.CalledProcessError, SystemExit) as error:
        print("FFmpeg not available, nbt_decoder is skipped:", error)
    try:
        add_carplay_deps(stage)   # lwIP, Monocypher, libopus, FAAD2 for nbt_carplay; without them it is skipped
    except (OSError, subprocess.CalledProcessError, SystemExit) as error:
        print("lwIP / Monocypher not available, nbt_carplay is skipped:", error)
    if compare:
        add_expected(stage, compare.resolve())

    programs = out / "programs"
    print("compiling in", work, flush=True)
    try:
        built = build_qnx.build(work, programs, local_setup.HMI_LIBS, out / "build.log", jobs)
    except SystemExit as error:
        raise SystemExit("%s\nfull log: %s" % (error, out / "build.log"))
    for name in PROGRAMS:
        if name not in built:
            print("not built:", name)
    resources = out / "plugin-resources"
    subprocess.run([sys.executable, str(ROOT / "src/idrive/make_aa_entry_resources.py"), str(resources)], check=True)
    shutil.copy(ROOT / "scripts/nbt-aa-boot.sh", programs / "boot.sh")
    shutil.copy(ROOT / "scripts/nbt-aa-restart.sh", programs / "restart.sh")
    print("programs:", programs)
    print("plugin XML/manifest/texts:", resources)
    return out


if __name__ == "__main__":
    raise SystemExit(main())

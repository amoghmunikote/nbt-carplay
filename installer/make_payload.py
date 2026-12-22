"""Collect the car-tested build outputs into installer/payload (+ manifest.json with SHA-256 per file).
Usage: python installer/make_payload.py [version]
       python installer/make_payload.py [version] --built build/qnx-build-<time>
version: as given; without it build_version() (user 2026-12-07): <date>-<commit>+CLEAN or +DIRTY.
The payload contains binaries; it is not committed (see .gitignore) but bundled into the
release builds. Slots (user 2026-12-06): the files of one version (the real plugin libNbtAppleCarplayMain.so, its XML and
texts, boot.sh and the programs) are in slot/ and have the target {slot}/<name>, which the installer puts into
NbtAppleCarplayRT/slot-a or slot-b; plugin/ holds only the loader libNbtAppleCarplay.so and the manifest, the files of
Plugins/NbtAppleCarplay; rt/ the files shared by both slots (CarPlay's car icon). Rebuild libNbtAppleCarplay.so in the QNX VM after any change to src/hmi/cp_entry_plugin.cpp first.
--built takes the programs and plugin files from a scripts/build_all.py run instead of the developer's build folders,
plus nbt_reset (Advanced > Reboot).
"""
import argparse
import hashlib
import json
import shutil
import subprocess
import time
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
OUT = REPO / 'installer' / 'payload'
RT = '/var/opt/hmi/data/rw/NbtAppleCarplayRT'
PLUGIN = '/var/opt/hmi/data/rw/Plugins/NbtAppleCarplay'
SLOT = '{slot}'   # the installer's slot folder, NbtAppleCarplayRT/slot-a or slot-b
# (payload name, target folder on the car, mode); the target's file name is the payload's
FILES = [
    ('slot/native_service', SLOT, '700'),
    ('slot/nbt_knob', SLOT, '700'),
    ('slot/nbt_cluster', SLOT, '700'),
    ('slot/accessory_window', SLOT, '700'),
    ('slot/boot.sh', SLOT, '700'),
    ('slot/restart.sh', SLOT, '700'),
    ('slot/gpu-watch.sh', SLOT, '700'),
    ('slot/a2i-shim.sh', SLOT, '700'),
    ('slot/libNbtAppleCarplayMain.so', SLOT, '755'),
    ('slot/NbtAppleCarplay.xml', SLOT, '644'),
    ('slot/NbtAppleCarplay_ALL_Texts.zip', SLOT, '644'),
    ('slot/NbtAppleCarplay_ALL_Images.zip', SLOT, '644'),
    ('plugin/libNbtAppleCarplay.so', PLUGIN, '755'),
    ('plugin/NbtAppleCarplay.manifest', PLUGIN, '644'),
]


def built_files(built):
    """(source, payload name, target path on the car, mode) for FILES, from a scripts/build_all.py output folder."""
    programs, resources = built / 'programs', built / 'plugin-resources'
    result = []
    for name, folder, mode in FILES:
        leaf = Path(name).name
        if leaf.startswith('NbtAppleCarplay'):   # the XML, the manifest, the texts and images
            source = resources / leaf
        elif leaf.endswith('.sh'):
            source = REPO / 'src' / 'service' / SCRIPTS[leaf]
        else:
            source = programs / leaf
        result.append((source, name, folder + '/' + leaf, mode))
    return result


SCRIPTS = {'boot.sh': 'nbt-cp-boot.sh', 'restart.sh': 'nbt-cp-restart.sh', 'gpu-watch.sh': 'nbt-gpu-watch.sh',
           'a2i-shim.sh': 'nbt-a2i-shim.sh'}


def git(*args):
    """git's output in the repository, stripped; None when git fails or is missing."""
    try:
        r = subprocess.run(['git', *args], cwd=str(REPO), capture_output=True, text=True)
    except OSError:
        return None
    return r.stdout.strip() if r.returncode == 0 else None


def build_version(base=None):
    """The package's version (user 2026-12-07), shown in iDrive's Settings > About: the release builds' name,
    <UTC date>.<run number>-<8 characters of the commit> (the workflow passes it as base), or here
    <UTC date>-<commit>; then +CLEAN when the working tree has no change (no modified or new file git sees) and the
    commit is on the remote (a remote branch contains it), else +DIRTY (also without git)."""
    commit = git('rev-parse', '--short=8', 'HEAD')
    if not base:
        base = time.strftime('%Y.%m.%d', time.gmtime()) + ('-' + commit if commit else '')
    clean = bool(commit) and git('status', '--porcelain') == '' and bool(git('branch', '-r', '--contains', 'HEAD'))
    return base + ('+CLEAN' if clean else '+DIRTY')


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('version', nargs='?', help='the package version (default: build_version())')
    parser.add_argument('--built', type=Path, required=True, help='output folder of scripts/build_all.py')
    parser.add_argument('--decoder', type=Path,
                        help='nbt_decoder to include (decoder mode). Default: the one --built has '
                             '(src/video/)')
    args = parser.parse_args()
    version = args.version or build_version()
    files = built_files(args.built.resolve())
    if not args.decoder and args.built:
        args.decoder = args.built.resolve() / 'programs' / 'nbt_decoder'
    if args.decoder and args.decoder.is_file():
        files = list(files) + [(args.decoder, 'slot/nbt_decoder', SLOT + '/nbt_decoder', '700')]
        print('including', args.decoder, '(decoder mode)')
    carplay = args.built.resolve() / 'programs' / 'nbt_carplay' if args.built else None
    if carplay and carplay.is_file():
        files = list(files) + [(carplay, 'slot/nbt_carplay', SLOT + '/nbt_carplay', '700')]
        print('including', carplay, '(CarPlay mode, used unless carplay.off is on the car)')
    # wireless CarPlay over the USB Wi-Fi stick: its programs (per slot) and the stick's firmware (both slots)
    wireless = [args.built.resolve() / 'programs' / n for n in ('nbt_carplay_wl', 'nbt_wifi', 'nbt_btlink', 'nbt_iapgate')]
    if all(p.is_file() for p in wireless):
        firmware = REPO / 'src' / 'wifi' / 'firmware'
        files = list(files) + [(p, 'slot/' + p.name, SLOT + '/' + p.name, '700') for p in wireless] + [
            (firmware / 'rtwn-rtl8188eufw.fw', 'rt/wifi-firmware/rtwn-rtl8188eufw.fw',
             RT + '/wifi-firmware/rtwn-rtl8188eufw.fw', '644'),
            (firmware / 'LICENSE', 'rt/wifi-firmware/LICENSE', RT + '/wifi-firmware/LICENSE', '644')]
        print('including wireless CarPlay')
    else:
        print('NOT including wireless CarPlay: one of its programs did not build')
    # CarPlay's car icon: assets/carplay-icon.png, or the driver's own local/carplay.oem-icon.png (a PNG of at most
    # 192 x 192; nbt_carplay takes it before the car's own logo, cp_airplay.c, oem_icon). Shared by both slots.
    icon = REPO / 'local' / 'carplay.oem-icon.png'
    if not icon.is_file():
        icon = REPO / 'assets' / 'carplay-icon.png'
    files = list(files) + [(icon, 'rt/carplay.oem-icon.png', RT + '/carplay.oem-icon.png', '644')]
    shim = args.built.resolve() / 'programs' / 'libnbt_a2i_shim.so' if args.built else None
    if shim and shim.is_file():
        files = list(files) + [(shim, 'slot/libnbt_a2i_shim.so', SLOT + '/libnbt_a2i_shim.so', '755')]
    if OUT.exists():
        shutil.rmtree(OUT)
    entries = []
    for source, name, target, mode in files:
        data = source.read_bytes()
        if name.endswith('.sh'):
            data = data.replace(b'\r\n', b'\n')     # the car's shell does not accept CR
        destination = OUT / name
        destination.parent.mkdir(parents=True, exist_ok=True)
        destination.write_bytes(data)
        entries.append({'source': name, 'target': target, 'mode': mode, 'size': len(data),
                        'sha256': hashlib.sha256(data).hexdigest()})
        print('%-42s %8d' % (name, len(data)))
    # layout "slots": the installer refuses a payload without it (and an older installer this one, as its targets
    # name {slot})
    (OUT / 'manifest.json').write_text(json.dumps({'version': version, 'layout': 'slots', 'files': entries}, indent=2),
                                       encoding='utf-8')
    print('payload', version, '->', OUT)


if __name__ == '__main__':
    main()

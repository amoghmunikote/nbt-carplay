"""Deploy the iDrive plugin to the BMW NBT Emulator (github.com/DAviS0d/BMW-NBT-Emulator) and start it, to test the
menus and pages without a car. Started by build_all.py --emulator <folder>.

The emulator boots the original NBT firmware image in QEMU, with nothing on disk and no network, so nothing can be
installed into it the usual way. Instead this builds a copy of its native-profile image with the plugin inside:

  - the plugin's six files go into the image under /boot/aa/NbtAppleCarplay: the loader and the manifest
    (installer/payload/plugin/), the real plugin, its XML and its texts and images (installer/payload/slot/);
  - the startup script copies them as the installer does on the car, right before HmiMain3D starts (its RAM disk):
    the loader and the manifest to /var/opt/hmi/data/rw/Plugins/NbtAppleCarplay, the others to slot a
    (NbtAppleCarplayRT/slot-a, with the payload's version in its version file; the slot file says a), and creates
    /fs/ram3;
  - NBT_EMULATOR_SETUP (environment): shell commands run right after that, to test the slots (a second slot, a mark,
    the slot file) and the stick (/fs/usb0/disable_carplay.txt), e.g.
      /boot/bin/cp -r /var/opt/hmi/data/rw/NbtAppleCarplayRT/slot-a /var/opt/hmi/data/rw/NbtAppleCarplayRT/slot-b;
  - the plugin's log (/fs/ram3/nbt-cp-plugin.log) is a link to the serial port: each line is in the run's
    serial_com1.log as the plugin writes it (emulator 2026-12-07; the plugin opens the file for each line);
  - 45 s after the HMI start it copies /fs/ram3's listing, the slot info and the HMI's trace file into
    serial_com1.log (NBT_CP_PLUGIN_LOG_BEGIN / NBT_OTF_DUMP_BEGIN);
  - nbt_hmi_start (scripts/emulator/hmi_start.c) gives iDrive's start the CPU the emulator takes from it: a thread
    of HmiMain3D spins there (a data item it waits with is missing) and kept the start from running, so the plugin
    was created about 94 s after HmiMain3D started; with it about 10 s (emulator 2026-12-07);
  - fake_diag (scripts/emulator/fake_diag.c) plays the head unit's own diagnostic server (port 6801), which the
    emulator does not run, for nbt_reset (Advanced > Reboot), which goes into slot a. A step can be made to fail once:
    /fs/ram3/fake-diag-fail (in fake_diag.c), e.g. from NBT_EMULATOR_SETUP;
  - /bin/sh: the plugin starts nbt_reset through /bin/sh with iDrive's environment, as on the car; there it is
    sh_wrapper (scripts/emulator/sh_wrapper.c), which drops the emulator's LD_PRELOAD for HmiMain3D (the car's
    HmiMain3D has none) and runs the image's shell.

No service programs (no phone): the emulator plays the parts below in their place; if nbt_knob does not build, only
the plugin, and the page shows no phone session. Nothing in the emulator's folder is changed: its own tools
(tools/inspect_nbt_ifs.py, tools/repack_nbt_ifs.py) build the copy into local/emulator/ of this repository, and its
viewer is started with that image in place of its native one.

The emulator plays the car's parts our programs talk to (user 2026-12-06: emulate what our programs expect):
  - nbt_knob runs there too (from the package's folder, as native_service starts it), with its MOST client on the
    emulator's MOST server;
  - the iDrive controller sends its keys on MOST as the car's does (scripts/emulator/ccs_controller.py), so iDrive
    and nbt_knob both get them; the viewer's actions also take "press:back" / "release:back" (a held key);
  - a CarPlay session: /fs/ram3/nbt-cp-state as native_service writes it when a phone is connected (EMULATED_PHONE),
    every 2 s as native_service does (the plugin takes the file only while it is fresh);
  - the session's stages: /fs/ram3/nbt-cp-step as native_service and nbt_carplay write it while the
    session is set up (EMULATED_STEPS, one every STEP_PACE seconds from 36 s after the HMI start, then "ready"), so the
    page shows them before "Device connected"; NBT_EMULATOR_STEPS=carplay|all|none chooses the list
    (default: the emulated phone's);
  - iDrive's own trace (HmiMain3D's OTF output, filtered by the emulator's libnbt_otf_quiet.so) unfiltered
    (libnbt_otf_platform_debug.so, also in its image), copied into serial_com1.log again 260 s after the HMI start.

Emulator 2026-12-06: nbt_knob's start at boot brings the page up about 1 s after the session appears: MENU first to
get to the main menu.

Standalone, with the plugin files already in installer/payload (plugin/ and slot/):
  python scripts/emulator.py <emulator folder> [--phone carplay|none]
(--phone: the session it plays, CarPlay by default; none = native_service running without a phone)
"""
import json
import os
import struct
import subprocess
import sys
import time
from pathlib import Path

NATIVE_IFS = "work/bridge-v2/ifs/walthread_keyboard_dma_v2_native.ifs"
RUNNER = "work/graphics-port/hmi-runner"
# the plugin's files in the payload (installer/payload/<folder>/<name>), as the installer places them: the loader and
# the manifest in Plugins/NbtAppleCarplay, the rest in a slot (user 2026-12-06)
PLUGIN_FILES = ("libNbtAppleCarplay.so", "NbtAppleCarplay.manifest")
SLOT_FILES = ("libNbtAppleCarplayMain.so", "NbtAppleCarplay.xml", "NbtAppleCarplay_ALL_Texts.zip",
              "NbtAppleCarplay_ALL_Images.zip")
FILES = tuple(("slot", name) for name in SLOT_FILES) + tuple(("plugin", name) for name in PLUGIN_FILES)
IMAGE_DIR = "/boot/aa/NbtAppleCarplay"
PLUGIN_DIR = "/var/opt/hmi/data/rw/Plugins/NbtAppleCarplay"
RT_DIR = "/var/opt/hmi/data/rw/NbtAppleCarplayRT"
ANCHOR = b"echo HMI_ORIGINAL_RUN_TEST;"   # in the startup-script record that starts HmiMain3D
ROOT = Path(__file__).resolve().parent.parent
BRIDGE = "work/bridge-v2"
ZIG = "work/graphics-port/toolchain/zig-x86_64-windows-0.15.2/zig.exe"
# the emulator's own guest programs and ours it runs (QNX toolchain, scripts/build_qnx.py's flags): name -> source,
# path in the image. nbt_reset (src/hmi/reboot) is copied into slot a as the installer puts it.
GUEST = {"nbt_hmi_start": ("scripts/emulator/hmi_start.c", "/boot/aa/nbt_hmi_start", []),
         "fake_diag": ("scripts/emulator/fake_diag.c", "/boot/aa/fake_diag", ["-lsocket"]),
         "nbt_reset": ("src/hmi/reboot/nbt_reset.c", "/boot/aa/nbt_reset", ["-lsocket"]),
         "sh_wrapper": ("scripts/emulator/sh_wrapper.c", "/boot/aa/sh_wrapper", ["-static"])}
KNOB = "/boot/aa/nbt_knob"
EMULATED_PHONE = "carplay"                # the session nbt-cp-state says runs: carplay or none
# the session's stages as the programs write them (src/service/nbt_native_service.c, src/carplay/*.c),
# in their order; "ready" last
EMULATED_STEPS = {
    "carplay": ["iPhone found: starting the picture decoder", "CarPlay: starting",
                "CarPlay: waiting for the iPhone on USB", "CarPlay: switching the iPhone to CarPlay mode",
                "CarPlay: connecting to the iPhone", "Tap Trust on the iPhone", "CarPlay: connecting to the iPhone",
                "CarPlay: the iPhone is checking the car", "CarPlay: waiting for the iPhone to connect",
                "CarPlay: securing the connection", "CarPlay: waiting for the picture", "ready"]}
STEP_PACE = 2                             # seconds per stage
STEPS_FILE = "/boot/aa/emulated-steps.txt"


def emulated_steps():
    """The stages the emulator plays (NBT_EMULATOR_STEPS, default the emulated phone's), [] for none."""
    which = os.environ.get("NBT_EMULATOR_STEPS", "").strip() or ("none" if EMULATED_PHONE == "none" else
                                                                 EMULATED_PHONE)
    if which == "all":
        return EMULATED_STEPS["carplay"]
    return EMULATED_STEPS.get(which, [])
HMI_TRACE = (b"/boot/lib/libnbt_otf_quiet.so", b"/boot/lib/libnbt_otf_platform_debug.so")   # preload swapped
DSI_LIB = "/boot/lib/libsys_dsi_colibry.so.3"   # the emulator's DSI library (the car's is in /opt/sys/lib)
# the C++ runtime nbt_knob's MOST client needs: the car has it, the emulator's image only libcpp-ne.so.4 (emulator
# 2026-12-06: "ldd:FATAL: Could not load library libcpp.so.4"), so the QNX 6.5 SDK's copy goes in
CPP_RUNTIME = ("boot/lib/libcpp.so.4", "target/qnx6/x86/lib/libcpp.so.4")


def check(emulator):
    """The emulator folder as needed here (cloned with Git LFS: the image is a 134-byte pointer otherwise)."""
    image = emulator / NATIVE_IFS
    for path in (image, emulator / "tools/repack_nbt_ifs.py", emulator / RUNNER / "viewer.py"):
        if not path.is_file():
            raise SystemExit("emulator: %s not found (is %s the BMW-NBT-Emulator folder?)" % (path, emulator))
    if image.stat().st_size < 1024 * 1024:
        raise SystemExit("emulator: %s is only a Git LFS pointer: git lfs pull in %s" % (image, emulator))


def install_commands(services=False, guest=(), version="emulator build"):
    slot = RT_DIR + "/slot-a"
    extra = ""
    if services:
        # the phone session, as native_service writes it, and nbt_knob from the package's folder on the emulator's DSI
        # library, its output into the serial log. At priority 13, as the emulator starts mtp2most: HmiMain3D runs at
        # 12 (-p1=12) and keeps the CPU busy, so at the default 10 a program got no CPU after its first 0.2 s
        # (emulator 2026-12-06)
        # native_service rewrites it every 2 s while it runs; the plugin takes an older one (8 s) as "service down"
        # and then ignores show requests ("CarPlay not running", emulator 2026-12-06): rewritten as often here,
        # at priority 13 too (at 10 the loop stopped once HmiMain3D was busy, emulator 2026-12-06). The shells that
        # wait to start them too: at 10 they woke only after about 94 s (emulator 2026-12-07)
        state = ("/boot/bin/on -p 13 /boot/bin/sh -c 'while :; do { %s} > /fs/ram3/nbt-cp-state.tmp; "
                 "/boot/bin/mv -f /fs/ram3/nbt-cp-state.tmp /fs/ram3/nbt-cp-state; /boot/bin/sleep 2; done' & " %
                 "".join("echo %s; " % line for line in
                         (("state=running", "phone=1", "session=1") if EMULATED_PHONE != "none" else
                          ("state=waiting_for_phone", "phone=0", "session=0")) + ("reboot=0", "kind=%s" % EMULATED_PHONE)))
        extra = ("/boot/bin/rm -f /fs/ram3/nbt-cp-state; %s"
                 "/boot/bin/on -p 13 /boot/bin/sh -c '/boot/bin/sleep 30; cd %s; "
                 "NBT_DSI_LIB=%s NBT_PTT_ASSISTANT=1 %s' & "
                 "/boot/bin/on -p 13 /boot/bin/sh -c '/boot/bin/sleep 260; echo NBT_OTF_DUMP3_BEGIN; "
                 "/boot/bin/cat /dev/shmem/nbt_otf_agent.bin; echo; echo NBT_OTF_DUMP3_END' & "
                 % (state, RT_DIR, DSI_LIB, KNOB))
        if emulated_steps():
            # the stages, one every STEP_PACE s (a "ready" in the middle of "all" holds 4 times as long)
            extra += ("/boot/bin/on -p 13 /boot/bin/sh -c '/boot/bin/sleep 36; while read s; do echo \"$s\" > "
                      "/fs/ram3/nbt-cp-step.tmp; /boot/bin/mv -f /fs/ram3/nbt-cp-step.tmp /fs/ram3/nbt-cp-step; "
                      "echo NBT_STEP $s; if [ \"$s\" = ready ]; then /boot/bin/sleep %d; else /boot/bin/sleep %d; fi; "
                      "done < %s' & " % (4 * STEP_PACE, STEP_PACE, STEPS_FILE))
    if "fake_diag" in guest:
        # the head unit's diagnostic server for nbt_reset; at 13, as the programs above
        extra = "/boot/bin/on -p 13 %s & %s" % (GUEST["fake_diag"][1], extra)
    if "nbt_reset" in guest:
        extra = "/boot/bin/cp %s %s/; %s" % (GUEST["nbt_reset"][1], slot, extra)
    if "nbt_hmi_start" in guest:
        # above HmiMain3D's threads, so that it sees the thread in time; it sleeps between its looks
        extra = "/boot/bin/on -p 30 %s & %s" % (GUEST["nbt_hmi_start"][1], extra)
    # the car's /bin/sh, through which the plugin starts nbt_reset
    extra = "/boot/bin/ln -sP %s /bin/sh; %s" % (GUEST["sh_wrapper"][1] if "sh_wrapper" in guest else "/boot/bin/sh", extra)
    return ("echo NBT_CP_PLUGIN_INSTALL; /boot/bin/mkdir -p %s %s /fs/sda1/ram3; "
            # the plugin's log straight to the serial log, line by line
            "/boot/bin/ln -sP /fs/sda1/ram3 /fs/ram3; /boot/bin/ln -sP /dev/ser1 /fs/ram3/nbt-cp-plugin.log; "
            # the output of the programs the plugin starts (nbt_reset's log), alike
            "/boot/bin/ln -sP /dev/ser1 /fs/ram3/nbt-reboot.log; "
            "/boot/bin/cp %s %s/; "
            "echo '%s' > %s/version; echo a > %s/slot; /boot/bin/cp %s %s/; %s"
            "/boot/bin/ls -l %s %s; "
            # the HMI's warnings only reach BMWOTFagent's trace file: into the serial log once the HMI is up
            "/boot/bin/on -p 13 /boot/bin/sh -c '/boot/bin/sleep 45; echo NBT_CP_PLUGIN_LOG_BEGIN; "
            "/boot/bin/ls -l /fs/ram3; "
            "/boot/bin/cat /fs/ram3/nbt-cp-slot-info; echo NBT_CP_PLUGIN_LOG_END; "
            "echo NBT_OTF_DUMP_BEGIN; /boot/bin/cat /dev/shmem/nbt_otf_agent.bin; echo; echo NBT_OTF_DUMP_END' & %s"
            % (PLUGIN_DIR, slot, " ".join("%s/%s" % (IMAGE_DIR, n) for n in SLOT_FILES), slot,
               version.replace("'", ""), slot, RT_DIR,
               " ".join("%s/%s" % (IMAGE_DIR, n) for n in PLUGIN_FILES), PLUGIN_DIR,
               os.environ.get("NBT_EMULATOR_SETUP", "").strip() + " " if os.environ.get("NBT_EMULATOR_SETUP") else "",
               PLUGIN_DIR, slot, extra)).encode("ascii")


def patch_startup(data, services=False, guest=(), version="emulator build", overlay=False):
    """Insert the plugin copy into the single startup-script record that starts HmiMain3D."""
    result, offset, patched = bytearray(), 0, 0
    while offset + 4 <= len(data):
        size = struct.unpack_from("<H", data, offset)[0]
        if not size:
            result.extend(data[offset:])
            break
        if size < 4 or offset + size > len(data):
            raise SystemExit("emulator: invalid QNX startup-script record")
        record = data[offset:offset + size]
        if ANCHOR in record:
            if record.count(ANCHOR) != 1 or b"NBT_CP_PLUGIN_INSTALL" in record:
                raise SystemExit("emulator: unexpected HMI start record (image already has the plugin?)")
            record = record.replace(ANCHOR, install_commands(services, guest, version, overlay) + ANCHOR)
            if services:
                if record.count(HMI_TRACE[0]) != 1:
                    raise SystemExit("emulator: HmiMain3D's preload list not as expected (%s)" % HMI_TRACE[0])
                record = record.replace(*HMI_TRACE)
            record = bytearray(record)
            record.extend(b"\0" * (-len(record) % 4))
            if len(record) > 0xffff:
                raise SystemExit("emulator: startup record too long")
            struct.pack_into("<H", record, 0, len(record))
            patched += 1
        result.extend(record)
        offset += size
    if patched != 1:
        raise SystemExit("emulator: expected exactly one HMI start record in the startup script")
    return bytes(result)


def replace_once(text, old, new, name):
    """Hook into a copy of the emulator's sources: old must occur exactly once (its line ends as the file's)."""
    if "\r\n" in text:
        old, new = old.replace("\n", "\r\n"), new.replace("\n", "\r\n")
    if text.count(old) != 1:
        raise SystemExit("emulator: %s: hook point found %d times (emulator sources changed?)" % (name, text.count(old)))
    return text.replace(old, new)


def build_knob(folder):
    """nbt_knob for the car's QNX (the project's toolchain, as scripts/build_qnx.py builds it, with the MOST client
    nbt_cluster uses); returns its path."""
    sys.path.insert(0, str(ROOT / "scripts"))
    import build_qnx
    build_qnx.use_toolchain()
    folder.mkdir(parents=True, exist_ok=True)
    knob_dir = ROOT / "src/controller"
    platform = ROOT / "src/platform"
    sources = [str(platform / n) for n in ("dsi_client.cpp", "most/client.cpp", "car/ccs_input.cpp")]
    knob = folder / "nbt_knob"
    subprocess.run([build_qnx.tool("qcc"), *build_qnx.CXX, "-I" + str(platform), *sorted(p.name for p in knob_dir.glob("*.cpp")), *sources,
                    "-o", str(knob)], check=True, cwd=str(knob_dir))
    return knob


def build_guest(folder):
    """The GUEST programs for the emulator's QNX; returns {name: path} of those that built (a failed one is left out,
    with a message)."""
    sys.path.insert(0, str(ROOT / "scripts"))
    import build_qnx
    build_qnx.use_toolchain()
    folder.mkdir(parents=True, exist_ok=True)
    result = {}
    for name, (source, _, libs) in GUEST.items():
        program = folder / name
        try:
            subprocess.run([build_qnx.tool("qcc"), *build_qnx.CC, "-O2", "-Wall", "-Wextra", "-Wc,-std=gnu99",
                            str(ROOT / source), *libs, "-o", str(program)], check=True)
            result[name] = program
        except (OSError, subprocess.CalledProcessError) as error:
            print("emulator: %s did not build (%s)%s" % (name, error, ": the plugin comes about 2 minutes after the start"
                                                         if name == "nbt_hmi_start" else ""))
    return result


def payload_version(payload):
    """The payload's version (its manifest), for the slot's version file as the installer writes it."""
    try:
        return str(json.loads((payload / "manifest.json").read_text(encoding="utf-8"))["version"])
    except (OSError, ValueError, KeyError):
        return "emulator build"


def build_image(emulator, payload, folder, knob=None, extra=None, guest=None):
    """A copy of the emulator's native image with the plugin (and nbt_knob, the GUEST programs, guest = {name: path},
    the extra files, {image path: file}), in folder/;
    returns its path."""
    missing = ["%s/%s" % f for f in FILES if not (payload / f[0] / f[1]).is_file()]
    if missing:
        raise SystemExit("emulator: missing in %s: %s" % (payload, ", ".join(missing)))
    sys.path.insert(0, str(emulator / "tools"))
    from inspect_nbt_ifs import find_imagefs
    from repack_nbt_ifs import repack
    source = emulator / NATIVE_IFS
    data = source.read_bytes()
    entry = next(e for e in find_imagefs(data)["entries"] if e["path"] == "proc/boot/.startupscript")
    folder.mkdir(parents=True, exist_ok=True)
    script = folder / "startupscript.bin"
    script.write_bytes(patch_startup(data[entry["absolute_offset"]:entry["absolute_offset"] + entry["size"]],
                                     knob is not None, tuple(guest or ()), payload_version(payload)))
    output = folder / "native_cp.ifs"
    output.unlink(missing_ok=True)
    add = {"%s/%s" % (IMAGE_DIR.lstrip("/"), name): payload / where / name for where, name in FILES}
    replace = {"proc/boot/.startupscript": script}
    if knob:
        add[KNOB.lstrip("/")] = knob
    for name, path in (guest or {}).items():
        add[GUEST[name][1].lstrip("/")] = path
    if knob and emulated_steps():
        steps = folder / "emulated-steps.txt"
        steps.write_text("".join(s + "\n" for s in emulated_steps()), encoding="ascii", newline="\n")
        add[STEPS_FILE.lstrip("/")] = steps
    add.update(extra or {})
    repack(source, output, replace, add, add_mode=0o755)
    return output


# the emulator's viewer with our image as its native one (its module constant), as its launcher starts it
# and the iDrive controller on MOST as the car's (scripts/emulator/ccs_controller.py)
VIEWER = """
import sys
from pathlib import Path
runner, image, renderer, ours = sys.argv[1:5]
sys.path[0:0] = [runner, str(Path(runner).parent / "native-controls"), ours]
import viewer
import ccs_controller
ccs_controller.install()
viewer.NATIVE_IFS = Path(image)
if renderer:
    viewer.DEFAULT_RENDERER = Path(renderer)
sys.argv = [viewer.__file__, "--native"]
viewer.main()
"""


def running(emulator):
    sys.path.insert(0, str(emulator / RUNNER))
    from webui import current
    return bool(current()[0])


def start(emulator, image):
    """Start the emulator's viewer on image (in the background: build_all.py ends, the window stays)."""
    runner = emulator / RUNNER
    sys.path.insert(0, str(runner))
    from webui import viewer_python
    python = viewer_python()
    pythonw = python.with_name("pythonw.exe")
    flags = subprocess.CREATE_NO_WINDOW if os.name == "nt" else 0
    subprocess.Popen([str(pythonw if pythonw.is_file() else python), "-c", VIEWER, str(runner), str(image),
                      "", str(ROOT / "scripts/emulator")],
                     cwd=str(emulator), stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL,
                     stderr=subprocess.DEVNULL, creationflags=flags)
    print("emulator started with", image)
    print("  no menu entry (CarSharing): our page opens by itself with the emulated phone, or with a long BACK")
    print("  its log: %s (newest run-*), the plugin's lines as it writes them"
          % (runner / "runs" / "run-*" / "serial_com1.log"))


PHONES = ("carplay", "none")


def deploy(emulator, payload, folder, phone=None):
    """Build the image with the plugin from the payload (installer/payload) into folder/ and start the emulator on it;
    with nbt_knob and the emulated session when nbt_knob builds; phone: the session it plays (PHONES, default
    EMULATED_PHONE)."""
    global EMULATED_PHONE
    if phone:
        EMULATED_PHONE = phone
    emulator = Path(emulator).resolve()
    check(emulator)
    if running(emulator):
        raise SystemExit("emulator: it is running, close its window first (then run again)")
    started = time.monotonic()
    knob, extra = None, {}
    try:
        knob = build_knob(folder / "out")
        import build_qnx   # on the path since build_knob
        runtime = build_qnx.find_sdp() / CPP_RUNTIME[1]
        if not runtime.is_file():
            raise OSError("%s not found (the QNX 6.5 SDK)" % runtime)
        extra[CPP_RUNTIME[0]] = runtime
        print("emulator: nbt_knob: %s" % knob)
    except (OSError, subprocess.CalledProcessError, SystemExit) as error:
        knob, extra = None, {}
        print("emulator: no nbt_knob (it did not build: %s); the plugin only" % error)
    try:
        guest = build_guest(folder / "out")
    except SystemExit as error:   # no toolchain
        guest = {}
        print("emulator: no guest programs (%s): the plugin comes about 2 minutes after the start" % error)
    image = build_image(emulator, payload, folder, knob, extra, guest)
    print("emulator image with the plugin: %s (%d s)" % (image, time.monotonic() - started))
    start(emulator, image)


if __name__ == "__main__":
    arguments = sys.argv[1:]
    phone = None
    if len(arguments) == 3 and arguments[1] == "--phone" and arguments[2] in PHONES:
        phone = arguments[2]   # the session the emulator plays (none: no phone connected)
        del arguments[1:]
    if len(arguments) != 1:
        raise SystemExit("usage: python scripts/emulator.py <emulator folder> [--phone carplay|none]")
    deploy(arguments[0], ROOT / "installer/payload", ROOT / "local/emulator", phone)

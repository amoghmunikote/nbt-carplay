"""Compile every program of the installed package with the QNX SDP 6.5.0 cross toolchain on this PC (local/QNX650).

Started by scripts/build_all.py, which prepares the work folder:
  src/                 this repository's src/ folder
  mbedtls-3.6.7/       Mbed TLS release with the legacy-UTCTime patch and the QNX config
  ffmpeg/, ffmpeg-config/, ffmpeg-asm/   FFmpeg for nbt_decoder (scripts/ffmpeg_qnx.py)
  lwip/, monocypher/      sources for nbt_carplay (scripts/carplay_deps.py)
  expected/            optional: binaries of an installer payload to compare against
The commands, options, source order and working folders are those of the former build in a QNX VM (build-qnx.sh,
build-ffmpeg-qnx.sh until 2026-11-29): Mbed TLS's object lists come from its own library/Makefile, compiled from
library/ as its make does, so file names the code embeds (__FILE__) stay the same.
"""
import os
import re
import shutil
import subprocess
import time
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
# The toolchain (QNX SDP 6.5.0 for Windows hosts), the first of: the folder in NBT_QNX650, the installer's C:\QNX650,
# local/QNX650 (a copy, e.g. from local.7z in CI).
SDP_VARIABLE = "NBT_QNX650"
SDP_PLACES = [Path("C:/QNX650")] if os.name == "nt" else []
LOCAL_SDP = ROOT / "local" / "QNX650"
# Its license: qcc reads it from $QNX_CONFIGURATION/license/. The first of: the folder in QNX_CONFIGURATION, where the
# installer and qnxactivate put it (C:\Program Files (x86)\QNX Software Systems on 64-bit Windows), local/qnxconfig.
CONFIGURATION_VARIABLE = "QNX_CONFIGURATION"
CONFIGURATION_PLACES = ([Path("C:/Program Files (x86)/QNX Software Systems"),
                         Path("C:/Program Files/QNX Software Systems")] if os.name == "nt" else [])
LOCAL_CONFIGURATION = ROOT / "local" / "qnxconfig"
CC = ["-V4.4.2,gcc_ntox86"]
CXX = ["-V4.4.2,gcc_ntox86_cpp", "-lang-c++", "-O1", "-Wall", "-D_QNX_SOURCE", "-Wc,-std=gnu++0x"]


def host_dir(sdp=None):
    return (sdp or find_sdp()) / "host" / ("win32" if os.name == "nt" else "linux") / "x86"


def has_qcc(sdp):
    return shutil.which("qcc", path=str(host_dir(sdp) / "usr" / "bin")) is not None


def find_sdp():
    """The toolchain folder: NBT_QNX650 if set (also when wrong: then it is reported missing), else C:/QNX650 if it
    has qcc, else local/QNX650."""
    if os.environ.get(SDP_VARIABLE):
        return Path(os.environ[SDP_VARIABLE])
    for place in SDP_PLACES:
        if has_qcc(place):
            return place
    return LOCAL_SDP


def find_configuration():
    """The license folder (with license/ in it): QNX_CONFIGURATION if set, else the installer's, else
    local/qnxconfig."""
    if os.environ.get(CONFIGURATION_VARIABLE):
        return Path(os.environ[CONFIGURATION_VARIABLE])
    for place in CONFIGURATION_PLACES:
        if (place / "license").is_dir():
            return place
    return LOCAL_CONFIGURATION


def tool(name):
    """Full path of a toolchain program (on Windows, subprocess looks programs up in this process's PATH only)."""
    found = shutil.which(name, path=str(host_dir() / "usr" / "bin"))
    if not found:
        raise SystemExit("%s not found in %s" % (name, host_dir() / "usr" / "bin"))
    return found


# the only functions the plugin's loader may take from outside (all in libc.so.3, which iDrive itself runs on)
LOADER_IMPORTS = {"access", "close", "dlopen", "dlsym", "open", "pathmgr_symlink", "pathmgr_unlink", "read", "rename",
                  "unlink", "write"}


def loader_command(qcc, output):
    """qcc arguments for src/hmi/cp_loader.c (run in src/hmi)."""
    return [qcc, "-V4.4.2,gcc_ntox86", "-O2", "-Wall", "-Wextra", "-shared", "-fPIC", "-nostdlib", "cp_loader.c",
            "-o", output]


def check_loader(path):
    """The loader must name no library (no NEEDED entry) and import only LOADER_IMPORTS."""
    dynamic = subprocess.run([tool("ntox86-readelf"), "-d", str(path)], stdout=subprocess.PIPE,
                             stderr=subprocess.STDOUT, check=True).stdout.decode()
    if "(NEEDED)" in dynamic:
        raise SystemExit("%s names a library:\n%s" % (path, dynamic))
    symbols = subprocess.run([tool("ntox86-nm"), "-D", str(path)], stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                             check=True).stdout.decode().split("\n")
    imports = {line.split()[-1] for line in symbols if line.split()[:1] == ["U"]}
    if imports - LOADER_IMPORTS:
        raise SystemExit("%s imports more than LOADER_IMPORTS: %s" % (path, ", ".join(sorted(imports - LOADER_IMPORTS))))


def toolchain_ok():
    return has_qcc(find_sdp())


def license_ok():
    return (find_configuration() / "license").is_dir()


def use_toolchain():
    """QNX_HOST / QNX_TARGET / PATH for the toolchain, and QNX_CONFIGURATION (the license), for this process and
    the compilers it starts."""
    sdp, configuration = find_sdp(), find_configuration()
    print("toolchain %s, license %s" % (sdp, configuration), flush=True)
    os.environ["QNX_CONFIGURATION"] = configuration.as_posix()
    os.environ["QNX_HOST"] = host_dir(sdp).as_posix()
    os.environ["QNX_TARGET"] = (sdp / "target" / "qnx6").as_posix()
    os.environ["PATH"] = str(host_dir(sdp) / "usr" / "bin") + os.pathsep + os.environ.get("PATH", "")


class Build:
    def __init__(self, work, out, log, jobs):
        self.work, self.out, self.log = work, out, log
        self.qcc, self.ar, self.strip = tool("qcc"), tool("ntox86-ar"), tool("ntox86-strip")
        self.jobs = max(1, jobs)
        self.pool = ThreadPoolExecutor(max_workers=self.jobs)
        self.started = time.monotonic()
        self.current, self.times = None, []   # the section running, (section, seconds) of the finished ones

    def say(self, text):
        print(text, flush=True)
        self.log.write(text + "\n")
        self.log.flush()

    def section(self, title=None):
        """End the running section (its time is kept), start the next one (title) if any."""
        now = time.monotonic()
        if self.current:
            self.times.append((self.current[0], now - self.current[1]))
        self.current = (title.split(" (")[0], now) if title else None
        if title:
            self.say("== " + title)

    def say_times(self):
        self.section()
        self.say("== compile times (%d compiler%s at once)" % (self.jobs, "" if self.jobs == 1 else "s"))
        for name, seconds in self.times:
            self.say("  %-58s %s" % (name, duration(seconds)))
        self.say("  %-58s %s" % ("total", duration(time.monotonic() - self.started)))

    def run(self, args, cwd, quiet=False):
        """One command; its output goes to build.log (and the console unless quiet). Returns True on success."""
        return self.run_all([(args, cwd)], quiet)[0]

    def run_all(self, jobs, quiet=False):
        """Independent commands [(args, cwd), ...] in parallel (--jobs at a time); their output goes to build.log in
        the given order (and to the console unless quiet). Returns one True / False per command."""
        def one(job):
            args, cwd = job
            result = subprocess.run(args, cwd=str(cwd), stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
            return result.returncode == 0, result.stdout.decode(errors="replace")

        results = list(self.pool.map(one, jobs))
        for (args, _), (_, text) in zip(jobs, results):
            self.log.write("$ " + " ".join(str(a) for a in args) + "\n" + text)
            if text.strip() and not quiet:
                print(text.rstrip(), flush=True)
        self.log.flush()
        return [ok for ok, _ in results]

    def must(self, args, cwd, quiet=False):
        self.must_all([(args, cwd)], quiet)

    def must_all(self, jobs, quiet=False):
        for (args, _), ok in zip(jobs, self.run_all(jobs, quiet)):
            if not ok:
                raise SystemExit("build failed: " + " ".join(str(a) for a in args[:3]) + " ... (see build.log)")

    def cc(self, *args):
        return [self.qcc, *CC, *args]

    def cxx(self, *args):
        return [self.qcc, *CXX, *args]


def duration(seconds):
    minutes, seconds = divmod(int(round(seconds)), 60)
    return "%d min %02d s" % (minutes, seconds) if minutes else "%d s" % seconds


def makefile_list(text, name):
    """The object names of NAME= in an Mbed TLS Makefile (backslash-continued, up to the blank comment line)."""
    match = re.search(r"^%s\s*=\s*\\\n(.*?)^\s*# This line is intentionally left blank" % name, text, re.M | re.S)
    if not match:
        raise SystemExit("Mbed TLS Makefile: no " + name)
    names = [line.strip().rstrip("\\").strip() for line in match.group(1).splitlines()]
    return [name for name in names if name]


def mbedtls(b):
    """As "make lib CC=qcc AR=ntox86-ar CFLAGS='-O2 -D_QNX_SOURCE -Wc,-std=gnu99'" with Mbed TLS's library/Makefile."""
    lib = b.work / "mbedtls-3.6.7" / "library"
    makefile = (lib / "Makefile").read_text()
    third = "../3rdparty/"   # $(dir $(lastword $(MAKEFILE_LIST))) of 3rdparty/Makefile.inc
    includes, third_objects = [], []
    for part in ("everest", "p256-m"):
        inc = (lib.parent / "3rdparty" / part / "Makefile.inc").read_text().replace("$(THIRDPARTY_DIR)", third)
        includes += re.findall(r"-I(\S+)", inc)
        third_objects += re.findall(r"(\S+\.o)", inc)
    crypto = makefile_list(makefile, "OBJS_CRYPTO") + third_objects
    flags = ["-Wall", "-Wextra", "-Wformat=2", "-Wno-format-nonliteral", "-I.", "-I../include",
             "-D_FILE_OFFSET_BITS=64", *["-I" + i for i in includes], "-O2", "-D_QNX_SOURCE", "-Wc,-std=gnu99"]
    libraries = (("libmbedcrypto.a", crypto), ("libmbedx509.a", makefile_list(makefile, "OBJS_X509")),
                 ("libmbedtls.a", makefile_list(makefile, "OBJS_TLS")))
    b.must_all([(b.cc(*flags, "-o", obj, "-c", obj[:-2] + ".c"), lib) for _, objects in libraries for obj in objects],
               quiet=True)
    for name, objects in libraries:
        b.must([b.ar, "-src", name, *objects], lib, quiet=True)


def ffmpeg(b):
    """FFmpeg 2.8.22 (H.264 decoder only) as static libraries for nbt_decoder (no configure: see
    scripts/ffmpeg_qnx.py). The libraries are kept in local/ffmpeg-lib-<KEY> and reused as long as nothing that goes
    into them changed."""
    w = b.work
    key = (w / "ffmpeg-config" / "KEY").read_text().strip()
    cache = ROOT / "local" / ("ffmpeg-lib-" + key)
    out, build = w / "ffmpeg-lib", w / "ffmpeg-build"
    for folder in (out / "include" / "libavutil", out / "include" / "vdpau", build):
        folder.mkdir(parents=True, exist_ok=True)
    cfg = w / "ffmpeg-config"
    shutil.copy(cfg / "config.h", out / "include" / "config.h")
    for name in ("avconfig.h", "ffversion.h"):
        shutil.copy(cfg / name, out / "include" / "libavutil" / name)
    for name in ("vdpau.h", "vdpau_x11.h"):   # FFmpeg's VDPAU interface
        shutil.copy(cfg / "vdpau" / name, out / "include" / "vdpau" / name)
    if all((cache / name).is_file() for name in ("libavcodec.a", "libavutil.a", "config.h")):
        for name in ("libavcodec.a", "libavutil.a"):
            shutil.copy(cache / name, out / name)
        shutil.copy(cache / "config.h", out / "include" / "config.h")
        b.say("FFmpeg: libraries from an earlier build (%s)" % cache)
        return
    defs = ["-D_ISOC99_SOURCE", "-D_FILE_OFFSET_BITS=64", "-D_LARGEFILE_SOURCE", "-D_QNX_SOURCE",
            "-D_POSIX_C_SOURCE=200112", "-D_XOPEN_SOURCE=600"]
    std = ["-Wc,-std=c99", "-Wc,-Werror=implicit-function-declaration"]
    config = out / "include" / "config.h"
    probed = []

    def set_value(name, ok):
        text = re.sub(r"^#define %s [01]$" % name, "#define %s %d" % (name, ok), config.read_text(), flags=re.M)
        config.write_text(text)
        probed.append("%s=%d" % (name, ok))

    # what the QNX C library has (configure would find this out): compile and link a call; each probe in its own
    # file, all at once
    names, jobs = [], []
    for name, headers, statements in PROBES:
        lines = ["#include <%s>" % h for h in headers.split()]
        lines += ["int main(void) { volatile double d = 0.5; volatile float f = 0.5f; char b[64]; (void)d; (void)f; "
                  "(void)b;", "  %s; return 0; }" % statements]
        (build / ("probe-%s.c" % name)).write_text("\n".join(lines) + "\n")
        names.append(name)
        jobs.append((b.cc(*defs, *std, "probe-%s.c" % name, "-o", "probe-" + name, "-lm"), build))
    # registers the inline assembly (CABAC) may use: not ebx with position-independent code, not ebp with a frame
    # pointer (configure's checks, in a function compiled with FFmpeg's options)
    for name, asm in (("HAVE_EBX_AVAILABLE", '"" :: "b"(0)'),
                      ("HAVE_EBP_AVAILABLE", '"xorl %%ebp, %%ebp" ::: "%ebp"')):
        (build / ("probe-%s.c" % name)).write_text("void f(void); void f(void) { __asm__ volatile(%s); } "
                                                   "int main(void) { f(); return 0; }\n" % asm)
        names.append(name)
        jobs.append((b.cc(*defs, *std, "-Wc,-O3", "-Wc,-fomit-frame-pointer", "probe-%s.c" % name,
                          "-o", "probe-" + name), build))
    for name, ok in zip(names, b.run_all(jobs, quiet=True)):
        set_value(name, int(ok))
    b.say("FFmpeg: C library probes: " + " ".join(probed))
    cflags = ["-I" + (out / "include").as_posix(), "-I" + (w / "ffmpeg").as_posix(), *defs, "-DHAVE_AV_CONFIG_H",
              "-D__unix__", *std, "-Wc,-march=i686", "-Wc,-O3", "-Wc,-fomit-frame-pointer", "-Wc,-fno-math-errno",
              "-Wc,-fno-signed-zeros", "-Wc,-fno-tree-vectorize", "-Wc,-Werror=return-type"]
    sources = [n for n in (cfg / "objects.txt").read_text().split() if n.endswith(".c")]
    b.say("FFmpeg: compiling %d files (a few minutes)" % len(sources))
    # relative source names, from the work folder, as before: FFmpeg's assertions embed them (__FILE__)
    b.must_all([(b.cc(*cflags, "-c", "ffmpeg/" + name, "-o", (build / (name.replace("/", "_")[:-2] + ".o")).as_posix()),
                 w) for name in sources], quiet=True)
    for obj in (w / "ffmpeg-asm").glob("*.o"):   # the assembly, assembled with yasm by build_all.py
        shutil.copy(obj, build / obj.name)
    for lib in ("libavcodec", "libavutil"):
        objects = sorted(p.name for p in build.glob(lib + "_*.o"))
        b.must([b.ar, "rcs", (out / (lib + ".a")).as_posix(), *objects], build, quiet=True)
    # keep them for the next build (only this version)
    for old in (ROOT / "local").glob("ffmpeg-lib-*"):
        if old != cache:
            shutil.rmtree(old, ignore_errors=True)
    cache.mkdir(parents=True, exist_ok=True)
    for name in ("libavcodec.a", "libavutil.a"):
        shutil.copy(out / name, cache / name)
    shutil.copy(config, cache / "config.h")


PROBES = [
    ("HAVE_MALLOC_H", "malloc.h", ""), ("HAVE_SYS_PARAM_H", "sys/param.h", ""), ("HAVE_UNISTD_H", "unistd.h", ""),
    ("HAVE_SYS_TIME_H", "sys/time.h", ""), ("HAVE_SYS_MMAN_H", "sys/mman.h", ""),
    ("HAVE_SYS_SELECT_H", "sys/select.h", ""), ("HAVE_SYS_RESOURCE_H", "sys/resource.h", ""),
    ("HAVE_DIRENT_H", "dirent.h", ""), ("HAVE_POLL_H", "poll.h", ""), ("HAVE_SYS_UN_H", "sys/un.h", ""),
    ("HAVE_TERMIOS_H", "termios.h", ""), ("HAVE_DLFCN_H", "dlfcn.h", ""),
    ("HAVE_ACCESS", "unistd.h", "access(b, 0)"), ("HAVE_ISATTY", "unistd.h", "isatty(0)"),
    ("HAVE_USLEEP", "unistd.h", "usleep(1)"), ("HAVE_SYSCONF", "unistd.h", "sysconf(0)"),
    ("HAVE_FCNTL", "fcntl.h", "fcntl(0, F_GETFL)"), ("HAVE_MKSTEMP", "stdlib.h unistd.h", "mkstemp(b)"),
    ("HAVE_MMAP", "sys/mman.h", "mmap(0, 0, PROT_READ, MAP_SHARED, 0, 0)"),
    ("HAVE_MPROTECT", "sys/mman.h", "mprotect(b, 0, PROT_READ)"),
    ("HAVE_STRERROR_R", "string.h", "strerror_r(1, b, sizeof(b))"),
    ("HAVE_CLOCK_GETTIME", "time.h", "struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t)"),
    ("HAVE_NANOSLEEP", "time.h", "struct timespec t = {0, 1}; nanosleep(&t, 0)"),
    ("HAVE_GETTIMEOFDAY", "sys/time.h", "struct timeval t; gettimeofday(&t, 0)"),
    ("HAVE_GMTIME_R", "time.h", "time_t t = 0; struct tm m; gmtime_r(&t, &m)"),
    ("HAVE_LOCALTIME_R", "time.h", "time_t t = 0; struct tm m; localtime_r(&t, &m)"),
    ("HAVE_GETRUSAGE", "sys/resource.h", "struct rusage u; getrusage(RUSAGE_SELF, &u)"),
    ("HAVE_PTHREAD_CANCEL", "pthread.h", "pthread_cancel(pthread_self())"),
    ("HAVE_ATANF", "math.h", "f = atanf(f)"), ("HAVE_ATAN2F", "math.h", "f = atan2f(f, f)"),
    ("HAVE_CBRT", "math.h", "d = cbrt(d)"), ("HAVE_CBRTF", "math.h", "f = cbrtf(f)"),
    ("HAVE_COPYSIGN", "math.h", "d = copysign(d, d)"), ("HAVE_COSF", "math.h", "f = cosf(f)"),
    ("HAVE_ERF", "math.h", "d = erf(d)"), ("HAVE_EXP2", "math.h", "d = exp2(d)"),
    ("HAVE_EXP2F", "math.h", "f = exp2f(f)"), ("HAVE_EXPF", "math.h", "f = expf(f)"),
    ("HAVE_ISINF", "math.h", "d = isinf(d)"), ("HAVE_ISNAN", "math.h", "d = isnan(d)"),
    ("HAVE_LDEXPF", "math.h", "f = ldexpf(f, 1)"), ("HAVE_LLRINT", "math.h", "d = llrint(d)"),
    ("HAVE_LLRINTF", "math.h", "f = llrintf(f)"), ("HAVE_LOG2", "math.h", "d = log2(d)"),
    ("HAVE_LOG2F", "math.h", "f = log2f(f)"), ("HAVE_LOG10F", "math.h", "f = log10f(f)"),
    ("HAVE_LRINT", "math.h", "d = lrint(d)"), ("HAVE_LRINTF", "math.h", "f = lrintf(f)"),
    ("HAVE_POWF", "math.h", "f = powf(f, f)"), ("HAVE_RINT", "math.h", "d = rint(d)"),
    ("HAVE_ROUND", "math.h", "d = round(d)"), ("HAVE_ROUNDF", "math.h", "f = roundf(f)"),
    ("HAVE_SINF", "math.h", "f = sinf(f)"), ("HAVE_TRUNC", "math.h", "d = trunc(d)"),
    ("HAVE_TRUNCF", "math.h", "f = truncf(f)"),
]

LWIP = ["core/init.c", "core/def.c", "core/inet_chksum.c", "core/ip.c", "core/mem.c", "core/memp.c", "core/netif.c",
        "core/pbuf.c", "core/sys.c", "core/tcp.c", "core/tcp_in.c", "core/tcp_out.c", "core/timeouts.c", "core/udp.c",
        "core/ipv6/ethip6.c", "core/ipv6/icmp6.c", "core/ipv6/inet6.c", "core/ipv6/ip6.c", "core/ipv6/ip6_addr.c",
        "core/ipv6/ip6_frag.c", "core/ipv6/mld6.c", "core/ipv6/nd6.c", "api/api_lib.c", "api/api_msg.c", "api/err.c",
        "api/netbuf.c", "api/sockets.c", "api/tcpip.c", "netif/ethernet.c"]
# nbt_carplay's sources, under src/carplay; CARPLAY_FOLDERS is its include path (the headers are included by name)
CARPLAY = ["core/nbt_carplay", "core/cp_util", "core/cp_input", "usb/cp_usb", "usb/cp_ncm", "usb/cp_net_lwip",
           "usb/lwip_port/sys_arch", "iap2/cp_acp", "iap2/cp_lockdown", "iap2/cp_iap2", "iap2/cp_bplist",
           "airplay/cp_crypto", *("airplay/cp_airplay" + part for part in ("", "_identity", "_tlv", "_wire", "_info", "_pairing",
                                              "_events", "_timing", "_setup", "_control")), "airplay/cp_screen", "audio/cp_audio", "audio/cp_codec",
           "audio/cp_mic", "phone/cp_tel", "phone/cp_callplan", "location/cp_location", "location/cp_dr",
           "location/cp_loc_feed"]
CARPLAY_FOLDERS = ["core", "usb", "usb/lwip_port", "iap2", "airplay", "audio", "phone", "location"]


def carplay(b, tlsinc, tlslibs):
    w = b.work
    objects = w / "carplay-obj"
    objects.mkdir(exist_ok=True)
    lw = w / "lwip" / "src"
    inc = ["-I" + p.as_posix() for p in (*(w / "src/carplay" / d for d in CARPLAY_FOLDERS), lw / "include",
                                         w / "monocypher/src", w / "monocypher/src/optional")] + tlsinc
    jobs = []
    # third-party code without warnings; ours with
    third = [lw / name for name in LWIP] + [w / "monocypher/src/monocypher.c",
                                            w / "monocypher/src/optional/monocypher-ed25519.c"]
    for c in third:
        jobs.append((b.cc("-O2", "-w", "-Wc,-std=gnu99", *inc, "-c", c.as_posix(),
                          "-o", (objects / (c.stem + ".o")).as_posix()), w))
    for c in CARPLAY:
        jobs.append((b.cc("-O2", "-Wall", "-Wextra", "-Wc,-std=gnu99", *inc, "-c", c + ".c",
                          "-o", (objects / ("cp-" + c.split("/")[-1] + ".o")).as_posix()), w / "src/carplay"))
    ok = all(b.run_all(jobs))
    # relative object names: one command line for a few hundred objects stays short
    link = sorted("carplay-obj/" + p.name for p in objects.glob("*.o"))
    if not (ok and b.run(b.cc(*link, *tlslibs, "-lusbdi", "-lm", "-o", (b.out / "nbt_carplay").as_posix()), w)):
        b.say("SKIPPED: nbt_carplay did not compile (see build.log)")


# nbt_wifi (src/wifi/): the access point on the USB Wi-Fi stick (TL-WN725N, RTL8188EUS). freebsd/ is FreeBSD's rtwn(4)
# chip code, unchanged, with compat/ in place of its kernel headers; rtwn_r88eu.c drives it
WIFI = ["nbt_wifi", "wifi_usb", "wifi_ap", "wifi_crypto", "wifi_dhcp", "wifi_link", "wifi_conf"]
RTWN = ["if_rtwn_efuse", "if_rtwn_fw",
        *("rtl8188e/r88e_" + n for n in ("init", "calib", "chan", "fw", "rf", "rom", "beacon", "tx")),
        "rtl8188e/usb/r88eu_init",
        *("rtl8192c/r92c_" + n for n in ("init", "calib", "chan", "rf", "llt", "rom", "beacon"))]


def wifi(b, tlsinc, tlslibs):
    src = b.work / "src" / "wifi"
    objects = b.work / "wifi-obj"
    objects.mkdir(exist_ok=True)
    flags = ["-O2", "-Wc,-std=gnu99"]
    chip = ["-Wc,-fcommon", "-Icompat", "-Ifreebsd", "-I."]
    units = [("freebsd/dev/rtwn/" + n, chip) for n in RTWN]
    units.append(("rtwn_r88eu", chip + ["-Wall"]))
    units += [(n, ["-Wall", "-Wextra", "-I.", *tlsinc]) for n in WIFI]
    jobs = [(b.cc(*flags, *extra, "-c", name + ".c", "-o", (objects / (name.split("/")[-1] + ".o")).as_posix()), src)
            for name, extra in units]
    ok = all(b.run_all(jobs))
    link = sorted("wifi-obj/" + p.name for p in objects.glob("*.o"))
    if not (ok and b.run(b.cc(*link, tlslibs[-1], "-lusbdi", "-lsocket", "-o", (b.out / "nbt_wifi").as_posix()), b.work)):
        b.say("SKIPPED: nbt_wifi did not compile (see build.log)")


# nbt_carplay_wl (src/carplay-wireless/): upstream nbt-aacp's CarPlay with its wireless modes, run instead of
# nbt_carplay while the USB Wi-Fi stick is in; the wired path does not use it
CARPLAY_WL = ["nbt_carplay", "cp_util", "cp_acp", "cp_usb", "cp_lockdown", "cp_iap2", "cp_ncm", "cp_net_lwip",
              "cp_bplist", "cp_crypto", "cp_airplay", "cp_screen", "cp_alt", "cp_audio", "cp_codec", "cp_mic",
              "cp_input", "cp_tel", "cp_callplan", "lwip_port/sys_arch", "cp_location", "cp_dr", "cp_loc_feed",
              "cp_wifi", "cp_bt", "cp_mdns", "cp_mdns_msg", "cp_web", "../wifi/wifi_link"]
LWIP_IPV4 = ["core/ipv4/etharp.c", "core/ipv4/icmp.c", "core/ipv4/ip4.c", "core/ipv4/ip4_addr.c",
             "core/ipv4/ip4_frag.c"]


def carplay_wireless(b, tlsinc, tlslibs):
    w = b.work
    src = w / "src" / "carplay-wireless"
    objects = w / "carplay-wl-obj"
    objects.mkdir(exist_ok=True)
    lw = w / "lwip" / "src"
    inc = ["-I" + p.as_posix() for p in (src, src / "lwip_port", lw / "include", w / "monocypher/src",
                                         w / "monocypher/src/optional", w / "opus/include", w / "faad2/include")] + tlsinc
    jobs = []

    def unit(flags, c, name):
        jobs.append((b.cc(*flags, "-c", c, "-o", (objects / (name + ".o")).as_posix()), src))

    own = ["-O2", "-Wc,-std=gnu99"]
    for c in [lw / n for n in LWIP + LWIP_IPV4] + [w / "monocypher/src/monocypher.c",
                                                  w / "monocypher/src/optional/monocypher-ed25519.c"]:
        unit([*own, "-w", *inc], c.as_posix(), c.stem)
    o = w / "opus"
    skip = {"opus_custom_demo.c", "opus_compare.c", "opus_demo.c", "repacketizer_demo.c"}
    opus_inc = ["-I" + (o / d).as_posix() for d in ("include", "celt", "silk", "silk/float")]
    for folder in ("celt", "silk", "silk/float", "src"):
        for c in sorted((o / folder).glob("*.c")):
            if c.name not in skip:
                unit([*own, "-w", "-DOPUS_BUILD", "-DUSE_ALLOCA", "-DHAVE_LRINTF", "-DHAVE_LRINT", *opus_inc],
                     c.as_posix(), "opus-" + c.stem)
    # FAAD2 in fixed point: about half the time of floating point on the head unit's Atom (upstream, in a car)
    faad = [*own, "-w", "-DFIXED_POINT", "-DHAVE_INTTYPES_H=1", "-DHAVE_MEMCPY=1", "-DHAVE_STRING_H=1",
            "-DHAVE_STRINGS_H=1", "-DHAVE_SYS_STAT_H=1", "-DHAVE_SYS_TYPES_H=1", "-DHAVE_LRINTF=1",
            '-DPACKAGE_VERSION="2.11.2"', "-I" + (w / "faad2/include").as_posix(),
            "-I" + (w / "faad2/libfaad").as_posix()]
    for c in sorted((w / "faad2" / "libfaad").glob("*.c")):
        unit(faad, c.as_posix(), "faad-" + c.stem)
    for c in CARPLAY_WL:   # without CP_ALT: no AltScreen
        unit([*own, "-Wall", "-Wextra", *inc], c + ".c", "cp-" + c.split("/")[-1])
    ok = all(b.run_all(jobs))
    link = sorted("carplay-wl-obj/" + p.name for p in objects.glob("*.o"))
    if not (ok and b.run(b.cc(*link, *tlslibs, "-lusbdi", "-lsocket", "-lm", "-o",
                              (b.out / "nbt_carplay_wl").as_posix()), w)):
        b.say("SKIPPED: nbt_carplay_wl did not compile (see build.log)")


def build(work, out, hmi_libs, log_path, jobs=None):
    """All programs into out/, up to `jobs` compiler runs at once (default: one per CPU); returns the names built.
    Raises SystemExit when a required program fails."""
    use_toolchain()
    out.mkdir(parents=True, exist_ok=True)
    with open(log_path, "w", encoding="utf-8") as log:
        b = Build(work, out, log, jobs or os.cpu_count() or 1)
        try:
            return compile_all(b, work, out, hmi_libs)
        finally:
            b.pool.shutdown()


def compile_all(b, work, out, hmi_libs):
    def o(name):
        return (out / name).as_posix()

    w = work
    service, controller, cluster = (w / "src" / d for d in ("service", "controller", "cluster"))
    platform = w / "src/platform"
    tlsinc = ["-I" + (w / "mbedtls-3.6.7/include").as_posix()]
    tlslibs = [(w / "mbedtls-3.6.7/library" / n).as_posix() for n in ("libmbedtls.a", "libmbedx509.a",
                                                                     "libmbedcrypto.a")]

    b.section("Mbed TLS 3.6.7 static libraries (a few minutes)")
    mbedtls(b)

    b.section("native_service, accessory_window")
    b.must_all([(b.cc("-O2", "-Wall", "-Wextra", "nbt_native_service.c", "-o", o("native_service")), service),
                (b.cc("-Wall", "-Wextra", "accessory_window.c", "-o", o("accessory_window")), service)])

    b.section("nbt_knob, nbt_cluster (MOST/DSI)")
    ref = [(platform / n).as_posix() for n in ("dsi_client.cpp", "most/client.cpp")]
    inc = "-I" + platform.as_posix()
    b.must_all([(b.cxx(inc, *sorted(p.name for p in controller.glob("*.cpp")), *ref, (platform / "car/ccs_input.cpp").as_posix(), "-o", o("nbt_knob")),
                 controller),
                (b.cxx(inc, "nbt_cluster.cpp", *ref, "-o", o("nbt_cluster"), "-lm"), cluster)])

    b.section("libnbt_a2i_shim.so (CarPlay calls in the car's call audio, loaded into natp by a2i-shim.sh)")
    if not b.run(b.cc("-O2", "-Wall", "-shared", "-fPIC", "-I../phone", "-I../core", "nbt_a2i_shim.c", "-o", o("libnbt_a2i_shim.so")),
                 w / "src/carplay/audio"):
        b.say("SKIPPED: libnbt_a2i_shim.so did not compile (see above)")

    b.section("nbt_decoder (decoder mode: FFmpeg 2.8.22 H.264 decoder + the car's video interface)")
    if not (w / "ffmpeg-config" / "KEY").is_file():
        b.say("SKIPPED: no FFmpeg sources (build_all.py could not get them)")
    else:
        try:
            ffmpeg(b)
            if not b.run(b.cc("-O2", "-Wall", "-Wextra", "-Wc,-std=gnu99",
                              "-I" + (w / "ffmpeg-lib/include").as_posix(), "-I" + (w / "ffmpeg").as_posix(),
                              *sorted(p.as_posix() for p in (w / "src/video").glob("*.c")),
                              (w / "ffmpeg-lib/libavcodec.a").as_posix(),
                              (w / "ffmpeg-lib/libavutil.a").as_posix(), "-lm", "-o", o("nbt_decoder")), w):
                b.say("SKIPPED: nbt_decoder did not compile (see above)")
        except SystemExit as error:
            b.say("SKIPPED: FFmpeg build failed (%s)" % error)

    b.section("HMI plugin: the real plugin libNbtAppleCarplayMain.so (in a slot) and its loader libNbtAppleCarplay.so")
    b.must([b.qcc, "-V4.4.2,gcc_ntox86_cpp-ne", "-O2", "-Wall", "-Wextra", "-shared", "-fPIC", "-fno-exceptions",
            "-fno-rtti", "-Wl,-z,defs", "cp_entry_plugin.cpp",
                     *sorted(p.name for pattern in ("plugin_*.cpp", "oe_*.cpp") for p in (w / "src/hmi").glob(pattern)), "-o", o("libNbtAppleCarplayMain.so"),
            "-L" + hmi_libs.as_posix(), "-lAppFramework.A", "-lCoreFramework.A"], w / "src/hmi")
    # the loader (src/hmi/cp_loader.c): no library at all, no start files; its few functions come from the libc
    # iDrive runs on
    b.must(loader_command(b.qcc, o("libNbtAppleCarplay.so")), w / "src/hmi")
    check_loader(out / "libNbtAppleCarplay.so")

    b.section("nbt_reset (Reboot: UDS 11 01 to the head unit's own diagnostic server)")
    b.must(b.cc("-O2", "-Wall", "-Wextra", "nbt_reset.c", "-lsocket", "-o", o("nbt_reset")), w / "src/hmi/reboot")

    b.section("nbt_wifi (wireless CarPlay: the access point on the USB Wi-Fi stick)")
    wifi(b, tlsinc, tlslibs)

    b.section("nbt_carplay (CarPlay: lwIP, Monocypher, Mbed TLS)")
    if not all((w / d).is_dir() for d in ("lwip/src", "monocypher/src")):
        b.say("SKIPPED: no lwIP / Monocypher sources (build_all.py could not get them)")
    else:
        carplay(b, tlsinc, tlslibs)

    b.section("nbt_iapgate, nbt_btlink (wireless CarPlay: the iPhone over the car's Bluetooth)")
    bt = w / "src/wireless-bt"
    b.must_all([(b.cc("-O2", "-Wall", "-Wextra", "-Wc,-std=gnu99", "nbt_iapgate.c", "-o", o("nbt_iapgate")), bt),
                (b.cc("-O2", "-Wall", "-Wc,-std=gnu99", "nbt_btlink.c", "aa_bt.c", "-o", o("nbt_btlink")), bt)])

    b.section("nbt_carplay_wl (wireless CarPlay: Opus, FAAD2, lwIP with IPv4)")
    if not all((w / d).is_dir() for d in ("lwip/src", "monocypher/src", "opus/celt", "faad2/libfaad")):
        b.say("SKIPPED: nbt_carplay_wl, a source library is missing (build_all.py could not get it)")
    else:
        carplay_wireless(b, tlsinc, tlslibs)

    built = sorted(p.name for p in out.iterdir() if p.is_file())
    b.say_times()
    b.say("== built")
    for name in built:
        b.say("  %-24s %9d bytes" % (name, (out / name).stat().st_size))

    expected = w / "expected"
    if expected.is_dir():
        b.say("== compare with expected/ (SAME = byte-identical, SAME-STRIPPED = identical without symbol tables)")
        cmp = w / "cmp"
        cmp.mkdir(exist_ok=True)
        for name in built:
            if not (expected / name).is_file():
                b.say("NO-REFERENCE  " + name)
                continue
            if (out / name).read_bytes() == (expected / name).read_bytes():
                b.say("SAME          " + name)
                continue
            shutil.copy(out / name, cmp / "a")
            shutil.copy(expected / name, cmp / "b")
            b.run([b.strip, "a", "b"], cmp, quiet=True)
            same = (cmp / "a").read_bytes() == (cmp / "b").read_bytes()
            b.say(("SAME-STRIPPED " if same else "DIFFERENT     ") + name)
    return built

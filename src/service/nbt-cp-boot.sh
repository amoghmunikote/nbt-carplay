#!/bin/sh
# CarPlay on the original NBT: start the service from the persistent package.
# Started by the HMI plugin (libNbtAppleCarplayMain.so) as soon as the HMI created it, and again when the page is opened
# while the service is not running. The plugin runs the boot.sh of the slot it was loaded from (user 2026-12-06:
# NbtAppleCarplayRT/slot-a or slot-b, each a complete version; the loader libNbtAppleCarplay.so picks one, see
# src/hmi/cp_loader.c): the programs come from this script's own folder ($S), the settings from the package folder
# ($P), shared by both slots. By hand: sh /var/opt/hmi/data/rw/NbtAppleCarplayRT/slot-a/boot.sh
# nbt_decoder shows the picture, iDrive controller (nbt_knob), RAM only at runtime.
# Disable everything: touch /var/opt/hmi/data/rw/NbtAppleCarplayRT/disabled (the loader then loads no plugin either)
P=/var/opt/hmi/data/rw/NbtAppleCarplayRT
case $0 in */*) S=${0%/*} ;; *) S=. ;; esac
R=/fs/ram3/nbt-cp-native
LOG=/fs/ram3/nbt-cp-boot.log
exec >> $LOG 2>&1
echo "=== boot.sh `date` (programs from $S)"
# the version in use first (user 2026-12-07: every log says what is being debugged); native_service puts it at the top
# of each program's log too (NBT_CP_VERSION, NBT_CP_SLOT below)
V=`sed 1q $S/version 2>/dev/null`
echo "version ${V:-unknown} (${S##*/})"
# first (2026-12-06): disabled starts nothing, not even the shim's link for natp below
if test -e $P/disabled; then echo 'disabled'; exit 0; fi
# CarPlay calls in the car's call audio: at every boot the shim is linked as natp's liba2i_client.so
# (process manager link, memory only) before the starter launches natp, which waits for the HMI. Guard: a2i-shim.trying
# is written before the link and removed once natp has run 60 s with the shim; still there at a boot (that boot did not
# get so far: a natp failing with the shim may reset the head unit), this boot goes without the shim and removes it, so
# the next one tries again. a2i-shim.off: never (a2i-shim.sh off / on).
# "Maintain Bluetooth" (iDrive's Advanced page, 2026-12-03; ticked: maintain-bt-on in the package; off by default since
# 2026-12-03, user): ticked = as before; unticked = the CarPlay-only call mode: the iPhone's calls through the car's
# own ring and call connections without Bluetooth, and the shim is not linked at all. Decided once per boot, like the
# link (natp loads its libraries at its start): /fs/ram3/nbt-cp-bt-mode says "on" or "off" for the whole boot (a
# change on the page applies after a reboot); nbt_knob and nbt_carplay read it.
if test ! -e /fs/ram3/nbt-cp-bt-mode; then
  if test -e $P/maintain-bt-on; then echo on > /fs/ram3/nbt-cp-bt-mode; else echo off > /fs/ram3/nbt-cp-bt-mode; fi
  echo "Maintain Bluetooth: `cat /fs/ram3/nbt-cp-bt-mode` for this boot"
fi
# The kill switch of the CarPlay-only call mode, without reinstalling: NBT_CP_TEL=0 in the environment (nbt_knob,
# nbt_carplay), also set from the package file cp-tel.off; Maintain Bluetooth off then behaves as on, without the shim.
if test -e $P/cp-tel.off; then export NBT_CP_TEL=0; echo "cp-tel.off: NBT_CP_TEL=0"; fi
if test "`cat /fs/ram3/nbt-cp-bt-mode`" = off; then
  echo "a2i-shim: not linked (Maintain Bluetooth off)"
elif test -e $P/a2i-shim.off; then
  echo "a2i-shim: off (a2i-shim.off)"
elif pidin -p natp arg 2>/dev/null | grep -q natp; then
  echo "a2i-shim: natp already running, not linked"
elif test -e $P/a2i-shim.trying; then
  rm -f $P/a2i-shim.trying
  echo "a2i-shim: the last boot with it did not get natp through 60 s: not linked this time"
elif test -f $S/libnbt_a2i_shim.so; then
  touch $P/a2i-shim.trying
  if ln -sP $S/libnbt_a2i_shim.so /opt/speech/lib/liba2i_client.so; then
    echo "a2i-shim: linked before natp"
    (sleep 60
     if pidin -p natp mem 2>/dev/null | grep -q nbt-a2i-real; then
       rm -f $P/a2i-shim.trying
       echo "a2i-shim: natp runs with it"
     else
       echo "a2i-shim: natp not running with it after 60 s"
     fi) &
  else
    rm -f $P/a2i-shim.trying
  fi
fi
# One service at a time: native_service's lock, with its pid in it (2026-12-13). A lock whose pid is gone was left by a
# native_service that was killed or crashed (it removes the lock only when it ends normally): no service would start
# again until a reboot. Its programs keep running without it (each in a process group of its own), so they are stopped
# first; nbt_decoder stays, the next native_service takes it over (decoder.pid). A lock without a pid (an older
# native_service) counts as running, as before.
if test -e $R/service.lock; then
  pid=`cat $R/service.lock 2>/dev/null`
  case "$pid" in
    ''|*[!0-9]*) echo 'service already running (lock)'; exit 0 ;;
  esac
  if kill -0 $pid 2>/dev/null; then echo "service already running (lock, pid $pid)"; exit 0; fi
  echo "service.lock left by native_service pid $pid, which is gone: its programs stopped, the lock removed"
  slay -f -Q nbt_carplay nbt_wifi nbt_btlink nbt_iapgate nbt_knob accessory_window 2>/dev/null
  sleep 1
  rm -f $R/service.lock
fi
mkdir -p $R
chmod 700 $R
for f in native_service nbt_knob accessory_window; do
  cp $S/$f $R/$f && chmod 700 $R/$f
done
# No gate (user 2026-11-12): the phone is taken at once, the session runs in the background and the picture stays hidden
# (/fs/ram3/nbt-cp-hidden) until the CarPlay page is opened. The old behaviour (phone only after the page was opened
# once): touch $P/gate-on ("Connect automatically" unticked in iDrive's menu; native_service looks at it before every
# connection, so this copy only matters for older native_service builds)
rm -f $R/gate.mode
if test -e $P/gate-on; then touch $R/gate.mode; echo 'gate on'; fi
# nbt_decoder (FFmpeg or the car's hardware decoder, the car's video path, src/video) shows the picture,
# at 60 fps. touch $P/decoder.30fps = 30 fps, $P/decoder.args = extra arguments, $P/decoder.stale = ms without a picture
# before its window hides (default 5000). In $R, decoder.mode and decoder.60fps tell native_service and nbt_knob.
# A running nbt_decoder (decoder.pid, native_service) outlives service restarts (2026-11-24: its car stream works once per
# boot): its program file stays, a new one in the package runs after a reboot.
rm -f $R/decoder.mode $R/decoder.60fps $R/decoder.bgvideo $R/decoder.args $R/decoder.stale $R/decoder.delay $R/decoder.720
test -e $R/decoder.pid || rm -f $R/nbt_decoder
rm -f $R/decoder.hw $R/decoder.hwfail
if test -f $S/nbt_decoder; then
  test -e $R/decoder.pid || { cp $S/nbt_decoder $R/nbt_decoder && chmod 700 $R/nbt_decoder; }
  test -x $R/nbt_decoder && touch $R/decoder.mode
  test -e $P/decoder.30fps || touch $R/decoder.60fps
  test -e $P/decoder.bgvideo && touch $R/decoder.bgvideo   # keep decoding while the page is not on screen (as before 2026-11-25)
  test -f $P/decoder.args && cp $P/decoder.args $R/decoder.args
  test -f $P/decoder.stale && cp $P/decoder.stale $R/decoder.stale
  test -e $P/decoder.800 || touch $R/decoder.720       # full screen 1280x720, top 480 rows 1:1 (default; touch $P/decoder.800 = 800x480 stretched)
  test -e $P/decoder.sw || touch $R/decoder.hw         # the car's hardware H.264 decoder (default since 2026-11-27; $P/decoder.sw = FFmpeg on the CPU, "Use software decoder" in iDrive's menu)
  test -f $P/decoder.delay && cp $P/decoder.delay $R/decoder.delay   # seconds after "MARKER HMIReady" at boot (default 2)
  echo "video: nbt_decoder (`test -e $R/decoder.60fps && echo 60 || echo 30` fps)"
fi
# CarPlay (wireless only): nbt_carplay, the access point on the car's own Wi-Fi module (nbt_wifi) and the car's Bluetooth
# (nbt_btlink, nbt_iapgate). touch $P/carplay.off = no CarPlay. $P/key.inside: which key search values mean "the key is in
# the car" (src/service/car_guard.h); read at every service start.
rm -f $R/nbt_carplay $R/nbt_carplay_wl $R/nbt_wifi $R/nbt_btlink $R/nbt_iapgate $R/key.inside
if test -f $S/nbt_carplay -a ! -e $P/carplay.off -a -e $R/decoder.mode; then
  for f in nbt_carplay nbt_wifi nbt_btlink nbt_iapgate; do
    test -f $S/$f && cp $S/$f $R/$f && chmod 700 $R/$f
  done
  test -f $P/key.inside && cp $P/key.inside $R/key.inside
  echo "CarPlay: wireless with the car's own Wi-Fi"
fi
# picture: full screen; with split800 ("16:9" on the HMI page) at the left edge, iDrive's split screen on the right
rm -f $R/split800
if test -e $P/split800; then touch $R/split800; fi
# Diagnostic logs on PERSISTENT storage (car 2026-11-07: after a drop-out SSH only worked again after a
# restart, and the RAM logs were gone). This start's set in logs, the one before kept as logs.prev; turned over here,
# before native_service starts, so that persistent logging (below) writes into this start's folder.
L=$P/logs
rm -r $L.prev 2>/dev/null
if test -d $L; then mv $L $L.prev; fi
mkdir -p $L
# Persistent logging (Advanced > Logging, user 2026-12-07; session-logs in the package, off by default): the session
# programs' logs (nbt_carplay, nbt_decoder, ...) and native.log are written straight into $L instead
# of RAM, line by line, so they reach a crash or a sudden restart (car 2026-12-07: a graphics driver crash restarted
# the head unit and the session's logs were gone with the RAM). native_service writes them there (NBT_CP_LOG_DIR) and
# keeps logs + logs.prev under 20 MB. Decided per service start: /fs/ram3/nbt-cp-logging tells the Logging page.
# Off: only the copies below, taken when the service's state changes.
NL=$R/native.log
unset NBT_CP_LOG_DIR
if test -e $P/session-logs; then
  export NBT_CP_LOG_DIR=$L
  NL=$L/native.log
  echo on > /fs/ram3/nbt-cp-logging
  echo "persistent logging: on ($L)"
else
  rm -f /fs/ram3/nbt-cp-logging
fi
export NBT_CP_VERSION="${V:-unknown}" NBT_CP_SLOT="${S##*/}"
# Advanced > "Use the car's GPS in CarPlay" (car-gps-on, off by default): nbt_carplay offers the iPhone the car's
# position, nbt_knob passes it the wheel counters and yaw rate
unset NBT_CAR_GPS
if test -e $P/car-gps-on; then export NBT_CAR_GPS=1; echo "car GPS for CarPlay: on"; fi
cd $R
LD_LIBRARY_PATH=/opt/mm/lib:/opt/mm/lib/cinemo:/lib:/usr/lib ./native_service </dev/null >$NL 2>&1 &
echo "native_service started pid=$!"

# CarPlay turn-by-turn in the instrument cluster (arrow, distance, street, road shield, lanes; nbt_cluster draws only
# while the phone guides and yields to the iDrive navigation). Disable: touch $P/cluster-off
if test -f $S/nbt_cluster -a ! -e $P/cluster-off; then
  # stop a running copy first: a running binary cannot be overwritten (car 2026-11-10: "cp: Resource busy")
  slay nbt_cluster 2>/dev/null
  sleep 1
  cp $S/nbt_cluster $R/nbt_cluster && chmod 700 $R/nbt_cluster
  # nbt_cluster asks 6WA or 6WB at the start (touch $P/cluster-6wa or $P/cluster-6wb to skip the question) and the
  # 6WA's colour HUD layout too (touch $P/cluster-f15-hud to force it)
  CA=
  test -e $P/cluster-6wa && CA=--6wa
  test -e $P/cluster-6wb && CA=--6wb
  F15=
  test -e $P/cluster-f15-hud && F15=--f15-hud
  (cd $R; LD_LIBRARY_PATH=/opt/sys/lib:/lib:/usr/lib ./nbt_cluster $CA $F15 </dev/null > /fs/ram3/nbt-cluster.log 2>&1 &)
  echo 'cluster guidance started'
fi

# optional passive MOST trace of the cluster graphics terminal (FBlock 0x82) right after the start, when the NBT creates
# its drawing instances (touch $P/trace-most; writes $L/most-boot-82.txt, 4 minutes, observe only)
if test -e $P/trace-most -a -x $R/nbt_knob; then
  (cd $R; LD_LIBRARY_PATH=/opt/sys/lib:/lib:/usr/lib ./nbt_knob --trace --filter 82 --seconds 240 --fifo /fs/ram3/nbt-trace-dummy.fifo > $L/most-boot-82.txt 2>&1 &)
  echo 'most boot trace started'
fi
# iDrive graphics hang recorder (2026-11-26): snapshots every 20 s from the first NVRM wait on, see gpu-watch.sh
if test ! -e $P/gpu-watch.off -a -f $S/gpu-watch.sh; then
  sh $S/gpu-watch.sh </dev/null >/dev/null 2>&1 &
fi
# optional read-only observer for the cluster investigation (touch $P/trace-cluster; writes $L/cluster-trace.txt)
if test -e $P/trace-cluster -a -f $P/cluster-trace.sh; then
  sh $P/cluster-trace.sh 3600 </dev/null >/dev/null 2>&1 &
  echo "cluster trace started pid=$!"
fi
# Copies into $L whenever the public state changes (connecting, running, draining, ...), so the flash sees a few small
# writes per session. The newest log of each session program as <kind>-last.log (carplay and nbt_decoder since
# 2026-12-07: CarPlay's logs were never copied); not with persistent logging, which has them in $L already.
(
  last='' lastk=''
  while test -e $R/service.lock -o -z "$last"; do
    # where the car's key is (nbt_knob, key_search.cpp): kept at once, a locked car's head unit goes off soon
    k=`ls -l /fs/ram3/nbt-cp-key.log 2>/dev/null`
    if test -n "$k" -a "$k" != "$lastk"; then lastk="$k"; cp /fs/ram3/nbt-cp-key.log $L/key.log; fi
    s=`cat /fs/ram3/nbt-cp-state 2>/dev/null | tr '\n' ' '`
    if test "$s" != "$last"; then
      last="$s"
      echo "`date +%T` $s" >> $L/states.txt
      cp /fs/ram3/nbt-cp-plugin.log /fs/ram3/nbt-cp-boot.log $L/ 2>/dev/null
      if test -z "$NBT_CP_LOG_DIR"; then
        cp $R/native.log $L/ 2>/dev/null
        cp $R/wifi.log $R/wifi.log.1 $R/btlink.log $R/iapgate.log $L/ 2>/dev/null
        for k in carplay nbt_decoder; do
          f=`ls -t $R/$k-*.log 2>/dev/null | sed 1q`
          if test -n "$f"; then cp $f $L/$k-last.log; fi
        done
      fi
      tail -200 $R/knob.log > $L/knob-tail.log 2>/dev/null
      tail -100 /fs/ram3/nbt-cluster.log > $L/cluster-tail.log 2>/dev/null
      sloginfo 2>/dev/null | grep -e DisplayManagerScreen -e nvideocapture -e 'WindowVisible' -e 'zorder' -e 'NVRM' -e watchdog -e nme -e Nme -e NME -e udio | tail -60 > $L/slog-tail.txt
    fi
    sleep 5
  done
  echo "`date +%T` service ended" >> $L/states.txt
) </dev/null >/dev/null 2>&1 &

#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# Copyright (C) 2026 Valentin Radu
#
# CarPlay calls in the car's own call audio: libnbt_a2i_shim.so in the hands-free engine natp.
# boot.sh links it at every boot before natp starts, unless "Maintain Bluetooth" is unticked in iDrive's Advanced page
# (no maintain-bt-on, the default: the CarPlay-only call mode, no shim; /fs/ram3/nbt-cp-bt-mode says which mode this boot has).
# In the running slot's folder (2026-12-06), which /fs/ram3/nbt-cp-slot links to:
#   sh /fs/ram3/nbt-cp-slot/a2i-shim.sh status   the link, natp's libraries, the logs
#   sh /fs/ram3/nbt-cp-slot/a2i-shim.sh off      not linked from the next boot on (a2i-shim.off)
#   sh /fs/ram3/nbt-cp-slot/a2i-shim.sh on       linked again from the next boot on
# natp is never stopped here: stopping it resets the head unit (car 2026-12-01).
P=/var/opt/hmi/data/rw/NbtAppleCarplayRT
L=/opt/speech/lib/liba2i_client.so
case "$1" in
status)
    ls -l $L
    echo "Maintain Bluetooth this boot: `cat /fs/ram3/nbt-cp-bt-mode 2>/dev/null`"
    pidin -p natp mem | grep -e a2i
    grep a2i-shim /fs/ram3/nbt-cp-boot.log
    tail -20 /fs/ram3/nbt-a2i-shim.log
    ;;
off)
    touch $P/a2i-shim.off && echo "off from the next boot on"
    ;;
on)
    rm -f $P/a2i-shim.off $P/a2i-shim.trying && echo "on from the next boot on"
    ;;
*)
    echo "usage: sh $0 status|off|on"
    exit 1
    ;;
esac

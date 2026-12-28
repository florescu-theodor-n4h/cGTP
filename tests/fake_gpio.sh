#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 cGTP contributors
#
# Stand-in hardware helper (and flasher) for the gpio module test: records
# every call.
log="$HOME/cgtp-gpio.log"
case "$1" in
read) echo "read $2" >>"$log"; echo 1 ;;
write) echo "write $2 $3" >>"$log"; echo "ok" ;;
serial) data=$(cat); echo "serial $2 $data" >>"$log"; echo "sent" ;;
serial-read) echo "serial-read $2 $3 $4" >>"$log"; echo "hello from $2" ;;
i2c | i3c) data=$(cat); echo "$1 $2 $3 $4 [$data]" >>"$log"; echo "aa bb" ;;
i2s) echo "i2s $2 $3" >>"$log"; echo "rms -20 dB" ;;
camera) echo "camera $2 $3 $4 $5" >>"$log"; echo "picture" >"$6"; echo "captured" ;;
-p) echo "flash $*" >>"$log"; echo "avrdude done" ;;
*) exit 2 ;;
esac

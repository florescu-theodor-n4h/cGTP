#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 cGTP contributors
#
# Stand-in hardware helper for the gpio module test: records every call.
log="$HOME/cgtp-gpio.log"
case "$1" in
read) echo "read $2" >>"$log"; echo 1 ;;
write) echo "write $2 $3" >>"$log"; echo "ok" ;;
serial) data=$(cat); echo "serial $2 $data" >>"$log"; echo "sent" ;;
*) exit 2 ;;
esac

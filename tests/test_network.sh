#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 cGTP contributors
#
# usage: test_network.sh DRIVER FLAKY_SERVER
set -eu
fifo="$(mktemp -u /tmp/cgtp-net.XXXXXX)"
mkfifo "$fifo"
python3 "$2" >"$fifo" &
server=$!
trap 'kill "$server" 2>/dev/null; rm -f "$fifo"' EXIT
read -r port <"$fifo"
"$1" "http://127.0.0.1:$port"

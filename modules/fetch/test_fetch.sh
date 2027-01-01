#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 cGTP contributors
#
# Runs test_fetch against a local HTTP server.
#
# usage: test_fetch.sh DRIVER SERVER_PY
set -eu
umask 022
driver="$(cd "$(dirname "$1")" && pwd)/$(basename "$1")"
dir="$(mktemp -d /tmp/cgtp-fetch-test.XXXXXX)"
pid=""
trap 'test -z "$pid" || kill "$pid" 2>/dev/null || :; rm -rf "$dir"' EXIT
python3 -B "$2" "$dir/port" &
pid=$!
i=0
while test ! -f "$dir/port"; do
	i=$((i + 1))
	test "$i" -lt 100 || exit 1
	sleep 0.1
done
read -r port <"$dir/port" || test -n "$port"
"$driver" "$port"

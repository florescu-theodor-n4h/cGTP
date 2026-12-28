#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 cGTP contributors
#
# Runs test_modules with the fake gpio helper in a private directory: the
# module rightly refuses helpers in group-writable directories.
#
# usage: test_modules.sh DRIVER FAKE_HELPER
set -eu
dir="$(mktemp -d /tmp/cgtp-modules-test.XXXXXX)"
trap 'rm -rf "$dir"' EXIT
chmod 755 "$dir"
cp "$2" "$dir/helper"
chmod 755 "$dir/helper"
HOME="$dir"
export HOME
# A capture directory and firmware for the gpio plugins.
mkdir "$dir/cap" "$dir/fw"
chmod 755 "$dir/cap" "$dir/fw"
printf ':0100000000FF\n:00000001FF\n' >"$dir/fw/good.hex"
printf ':0100000000FE\n:00000001FF\n' >"$dir/fw/bad.hex"
printf ':0100000000FF\n:00000001FF\n' >"$dir/fw/a:b.hex"
printf ':0100000000FF\n:00000001FF\n' >"$dir/outside.hex"
"$1" "$dir/helper"

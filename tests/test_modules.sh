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
"$1" "$dir/helper"

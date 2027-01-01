#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 cGTP contributors
#
# Runs test_modules with the fake gpio helper in a private directory: the
# module rightly refuses helpers in group-writable directories.
#
# usage: test_modules.sh DRIVER FAKE_HELPER
set -eu
# Trusted directories may not be group writable.
umask 022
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
# Background processes for the console module.
printf '#!/bin/sh\nwhile read -r l; do echo "UP:$l"; done\n' >"$dir/upper"
printf '#!/bin/sh\nfor i in 1 2 3; do echo "tick $i"; sleep 0.1; done\nsleep 5\n' >"$dir/ticker"
chmod 755 "$dir/upper" "$dir/ticker"
# A repository for the git module, with a hook that must never run.
if command -v git >/dev/null 2>&1; then
	git init -q "$dir/repo"
	git -C "$dir/repo" config user.name "cgtp test"
	git -C "$dir/repo" config user.email "test@example.invalid"
	printf 'first line\n' >"$dir/repo/notes.txt"
	git -C "$dir/repo" add notes.txt
	git -C "$dir/repo" commit -q -m initial
	printf '#!/bin/sh\ntouch "%s/HOOK_RAN"\n' "$dir" >"$dir/repo/.git/hooks/pre-commit"
	chmod 755 "$dir/repo/.git/hooks/pre-commit"
fi
"$1" "$dir/helper"

#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 cGTP contributors
#
# Runs test_coreutils inside a private fixture project.
#
# usage: test_coreutils.sh DRIVER
set -eu
umask 022
driver="$(cd "$(dirname "$1")" && pwd)/$(basename "$1")"
dir="$(mktemp -d /tmp/cgtp-cu-test.XXXXXX)"
trap 'rm -rf "$dir"' EXIT
chmod 755 "$dir"
p="$dir/project"
mkdir "$p" "$p/src" "$p/empty" "$p/.ssh" "$p/.git"
printf 'alpha one\nbeta two\nalpha one\ngamma 10\ndelta 9\n' >"$p/src/a.txt"
printf 'beta two\nepsilon\n' >"$p/src/b.txt"
printf 'x:1:y\nz:2:w\n' >"$p/src/fields"
printf 'abc' >"$p/abc"
printf 'bin\000ary' >"$p/blob"
printf 'aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa!\n' >"$p/evil"
printf 'SECRET=hunter2\n' >"$p/.env"
printf 'hunter2\n' >"$p/.ssh/config"
printf 'hunter2\n' >"$p/.git/config"
printf '#!/bin/sh\n' >"$p/run.sh"
chmod 755 "$p/run.sh"
printf 'outside hunter2\n' >"$dir/outside"
mkdir "$dir/elsewhere"
ln -s ../outside "$p/link"
ln -s "$dir/elsewhere" "$p/outdir"
ln -s "$dir/nowhere" "$p/dangling"
ln -s .env "$p/innocent"
cd "$p"
HOME="$dir"
export HOME
"$driver"
test ! -e "$dir/nowhere"
test "$(cat "$dir/outside")" = "outside hunter2"
test -z "$(ls -A "$dir/elsewhere")"
test "$(cat "$p/.env")" = "SECRET=hunter2"
test -x "$p/run.sh"

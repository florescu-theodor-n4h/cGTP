#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 cGTP contributors
#
# Runs test_ide inside a private fixture project. The build "root" for the
# container cases is a directory whose usr is the host's, mounted read only.
#
# usage: test_ide.sh DRIVER
set -eu
umask 022
driver="$(cd "$(dirname "$1")" && pwd)/$(basename "$1")"
dir="$(mktemp -d /tmp/cgtp-ide-test.XXXXXX)"
trap 'rm -rf "$dir"' EXIT
chmod 755 "$dir"
command -v git >/dev/null 2>&1 || exit 77
mkdir "$dir/project" "$dir/project/src" "$dir/root"
printf '#include <stdio.h>\n\n#define LIMIT 4\n\nstruct point {\n\tint x;\n};\n\n' >"$dir/project/src/a.c"
printf 'static int add_two(int x)\n{\n\treturn 2;\n}\n\nint use(void) { return add_two(LIMIT); }\n' \
	>>"$dir/project/src/a.c"
printf 'SECRET=hunter2\n' >"$dir/project/.env"
printf 'outside\n' >"$dir/outside"
ln -s ../outside "$dir/project/link"
ln -s "$dir/nowhere" "$dir/project/dangling"
printf 'echo "built in $(pwd)"\n' >"$dir/project/build.sh"
git init -q "$dir/project"
ln -s /usr "$dir/root/usr"
root=""
if command -v bwrap >/dev/null 2>&1 &&
	bwrap --unshare-all --ro-bind /usr /usr --symlink usr/lib /lib \
		--symlink usr/lib64 /lib64 --proc /proc /usr/bin/true 2>/dev/null; then
	root="$dir/root"
fi
cd "$dir/project"
HOME="$dir"
export HOME
"$driver" "$root"
test ! -e "$dir/nowhere"
test ! -e "$dir/project/.git/planted"
test "$(cat "$dir/outside")" = outside

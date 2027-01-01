#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 cGTP contributors
#
# Runs test_lsp inside a private meson-like fixture with a hand written
# compile_commands.json. Skipped without clangd.
#
# usage: test_lsp.sh DRIVER
set -eu
umask 022
driver="$(cd "$(dirname "$1")" && pwd)/$(basename "$1")"
test -x /usr/bin/clangd || exit 77
dir="$(mktemp -d /tmp/cgtp-lsp-test.XXXXXX)"
trap 'rm -rf "$dir"' EXIT
chmod 755 "$dir"
p="$dir/project"
mkdir "$p" "$p/src" "$p/include" "$p/builddir"
printf 'int add_two(int x);\n' >"$p/include/a.h"
printf '#include <stdio.h>\n#include "a.h"\n\n/* Adds two. */\nint add_two(int x)\n{\n\treturn x + SHIFT;\n}\n\nint sync_out(void)\n{\n\treturn fflush(stdout);\n}\n' \
	>"$p/src/a.c"
printf '#include "a.h"\n\nint use(void)\n{\n\treturn add_two(1);\n}\n' >"$p/src/b.c"
printf '#include "a.h"\n\nint bad(void)\n{\n\treturn missing;\n}\n' >"$p/src/bad.c"
printf 'int leak;\n' >"$dir/outside.c"
ln -s ../../outside.c "$p/src/link.c"
# $1 is the directory the database claims: the host's, or the container's /work.
database() {
	printf '[' >"$p/builddir/compile_commands.json"
	sep=""
	for f in a b bad; do
		printf '%s{"directory":"%s/builddir","command":"cc -I../include -DSHIFT=2 -Wall -c ../src/%s.c","file":"../src/%s.c"}' \
			"$sep" "$1" "$f" "$f" >>"$p/builddir/compile_commands.json"
		sep=","
	done
	printf ']\n' >>"$p/builddir/compile_commands.json"
}
cd "$p"
HOME="$dir"
export HOME
database "$p"
"$driver"
database /work
"$driver"
test ! -e "$p/.cache"

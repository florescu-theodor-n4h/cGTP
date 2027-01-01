#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 cGTP contributors
#
# Runs test_index inside private fixture repositories.
#
# usage: test_index.sh DRIVER
set -eu
umask 022
driver="$(cd "$(dirname "$1")" && pwd)/$(basename "$1")"
command -v git >/dev/null 2>&1 || exit 77
dir="$(mktemp -d /tmp/cgtp-index-test.XXXXXX)"
trap 'rm -rf "$dir"' EXIT
chmod 755 "$dir"
p="$dir/project"
mkdir "$p" "$p/src" "$p/docs" "$p/.ssh" "$p/build"
cat >"$p/src/tricky.c" <<'END'
/* A comment that mentions
struct ghost {
ghost_call(x)
*/
#include <stdio.h>
#define WRAP(x) \
do_wrap(x)
#  define SPACED 1
static const char *s = "struct fake {";
struct node *find_node(struct node *from)
{
	if (from) { while (1) { nested(from); } }
	return from;
}
static int proto(void); /* declared (only) */
int two_line_proto(int a,
                   int b);
int two_line(int a,
             int b)
{
	return '{' + "/*"[0];
}
// int commented_out(void)
enum color color_of(int c)
{
}
struct node *head;
struct wrapper {
	struct inner { int x; } in;
};
END
printf 'func (s *Server) Run(x int) {\n}\nfunc plain() {\n}\n' >"$p/src/main.go"
cat >"$p/src/app.py" <<'END'
"""
def nothing():
"""
# def hidden():
def handle(self):
    pass
print(handle)
END
printf "fn longest<'a>(x: &'a str) -> &'a str {\n}\nstruct Holder<'a> {\n}\n" >"$p/src/lib.rs"
printf 'plain words about find_node(\n' >"$p/docs/notes.txt"
printf 'SECRET=hunter2\n' >"$p/.env"
printf 'hunter2\n' >"$p/server.pem"
printf 'hunter2\n' >"$p/.ssh/config"
printf 'hunter2 outside\n' >"$dir/outside"
ln -s ../outside "$p/link.c"
ln -s .env "$p/innocent.c"
printf 'hunter2\000\n' >"$p/blob"
printf 'build/\n' >"$p/.gitignore"
printf 'ignored_marker\n' >"$p/build/out.c"
git init -q "$p"

# More names than the listing may hold.
big="$dir/big"
mkdir "$big"
git init -q "$big"
long=aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa
i=0
while [ "$i" -lt 1500 ]; do
	: >"$big/$long$long-$i"
	i=$((i + 1))
done
HOME="$dir"
export HOME
cd "$p"
"$driver"
cd "$big"
"$driver" big

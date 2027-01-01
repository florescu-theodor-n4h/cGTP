#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 cGTP contributors
#
# Only this test runs the fixture (to get a core dump and, where gdbserver is
# installed, a remote target); the module itself never runs a local program.
#
# usage: test_gdb.sh DRIVER FIXTURE
set -eu
umask 022
[ -x /usr/bin/gdb ] || exit 77
driver="$(cd "$(dirname "$1")" && pwd)/$(basename "$1")"
dir="$(mktemp -d /tmp/cgtp-gdb-test.XXXXXX)"
server=""
trap '[ -z "$server" ] || kill "$server" 2>/dev/null || true; rm -rf "$dir"' EXIT
chmod 755 "$dir"
mkdir "$dir/root"
cp "$2" "$dir/root/fixture"
printf 'x\n' >"$dir/outside"

core="-"
if /usr/bin/gdb -batch -nx -ex 'break helper' -ex run -ex 'next' \
	-ex "generate-core-file $dir/root/core" "$dir/root/fixture" >"$dir/core.log" 2>&1 &&
	[ -s "$dir/root/core" ]; then
	core="$dir/root/core"
fi

port="-"
if command -v gdbserver >/dev/null 2>&1; then
	gdbserver --once 127.0.0.1:0 "$dir/root/fixture" >"$dir/server.log" 2>&1 &
	server=$!
	i=0
	while [ "$port" = "-" ] && [ "$i" -lt 100 ]; do
		sleep 0.1
		i=$((i + 1))
		while read -r a b c d rest; do
			if [ "$a $b $c" = "Listening on port" ]; then
				port="$d"
			fi
		done <"$dir/server.log"
	done
fi

cat >"$dir/fake-gdb" <<'EOF'
#!/bin/sh
while read -r line; do
	token=${line%%-*}
	command=${line#"$token"}
	case "$command" in
	-target-select*)
		printf '~"%s\\n\\033"\n' "$command"
		echo "$token^connected"
		;;
	-exec-continue)
		echo "$token^running"
		echo '*stopped,reason="breakpoint-hit"'
		;;
	-exec-next) echo "$token^error,msg=\"cannot do that\"" ;;
	-exec-step) echo "$token^running" ;;
	-exec-interrupt) echo '*stopped,reason="signal-received"' ;;
	*) echo "$token^done" ;;
	esac
	echo '(gdb)'
done
EOF
chmod 755 "$dir/fake-gdb"

HOME="$dir"
export HOME
"$driver" "$dir/root" "$core" "$port" "$dir/fake-gdb"

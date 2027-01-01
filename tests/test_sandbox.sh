#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 cGTP contributors
#
# The sandbox verifier must refuse everything that is not really confined.
# The positive cases need a working bubblewrap and are skipped without it.
#
# usage: test_sandbox.sh DRIVER
set -eu

driver="$1"
root="$(mktemp -d /tmp/cgtp-sandbox-test.XXXXXX)"
trap 'rm -rf "$root"' EXIT
HOME="$root/home"
export HOME
mkdir "$HOME"
umask 022
fail=0

jail() {
	mkdir "$root/$1"
	printf '#!/bin/sh\n[ "$0" = __sandbox__ ] && echo "Sandbox enabled w/ namespaces (bwrap)"\n' \
		>"$root/$1/sandbox"
	printf '#!/bin/sh\n%s\n' "$2" >"$root/$1/run"
	chmod 755 "$root/$1/sandbox" "$root/$1/run"
}

expect() {
	want="$1"
	text="$2"
	shift 2
	if out=$("$driver" "$@" 2>&1); then got=0; else got=1; fi
	case "$got:$out" in
	"$want:"*"$text"*) ;;
	*)
		echo "FAIL $*: wanted $want '$text', got $got '$out'" >&2
		fail=1
		;;
	esac
}

jail liar 'exec /usr/bin/python3'
expect 1 "without isolation" "$root/liar/run" python

jail nomarker 'exec /usr/bin/python3'
rm "$root/nomarker/sandbox"
expect 1 "no 'sandbox' file" "$root/nomarker/run" python

jail mute 'exec /usr/bin/python3'
printf '#!/bin/sh\necho hello\n' >"$root/mute/sandbox"
expect 1 "did not confirm" "$root/mute/run" python

jail link 'true'
ln -sf /usr/bin/python3 "$root/link/run"
expect 1 "outside its sandbox" "$root/link/run" python

jail loose 'exec /usr/bin/python3'
chmod 777 "$root/loose"
expect 1 "writable by nobody else" "$root/loose/run" python

expect 1 "absolute path" "$root/liar/../liar/run" python

bw="bwrap --unshare-all --die-with-parent --new-session --ro-bind /usr /usr \
--symlink usr/bin /bin --symlink usr/lib /lib --symlink usr/lib64 /lib64 --proc /proc --dev /dev"

if $bw /usr/bin/true >/dev/null 2>&1; then
	jail py "exec $bw /usr/bin/python3"
	expect 0 accepted "$root/py/run" python
	jail pl "exec $bw /usr/bin/perl"
	expect 0 accepted "$root/pl/run" perl
	jail sh "exec $bw /usr/bin/sh"
	expect 0 accepted "$root/sh/run" shell
	jail leaky "exec $bw --ro-bind $HOME $HOME /usr/bin/python3"
	expect 1 "can read files in HOME" "$root/leaky/run" python
	jail selfmod "exec $bw --bind $root/selfmod $root/selfmod /usr/bin/python3"
	expect 1 "modify its own directory" "$root/selfmod/run" python
else
	echo "bubblewrap unavailable, positive cases skipped"
fi

exit "$fail"

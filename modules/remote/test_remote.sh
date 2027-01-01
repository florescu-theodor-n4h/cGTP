#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 cGTP contributors
#
# usage: test_remote.sh DRIVER
set -eu
umask 022
driver="$(cd "$(dirname "$1")" && pwd)/$(basename "$1")"
dir="$(mktemp -d /tmp/cgtp-remote-test.XXXXXX)"
trap 'rm -rf "$dir"' EXIT
chmod 755 "$dir"

cat >"$dir/ssh" <<'EOF'
#!/bin/sh
printf '%s\n' "$@"
echo "key=${ANTHROPIC_API_KEY-none}"
EOF
cat >"$dir/telnet" <<'EOF'
#!/bin/sh
echo "args $*"
printf '\377\373\001hello\033[31m\r\n'
while read -r line; do
	echo "got $line"
done
EOF
cat >"$dir/flash" <<'EOF'
#!/bin/sh
echo "ran $*"
case "$2" in
send) read -r line; echo "in=$line" ;;
stop) exit 3 ;;
esac
EOF
cat >"$dir/nmblookup" <<'EOF'
#!/bin/sh
echo "asked $*"
EOF
chmod 755 "$dir/ssh" "$dir/telnet" "$dir/flash" "$dir/nmblookup"

HOME="$dir"
ANTHROPIC_API_KEY=not-a-real-key
export HOME ANTHROPIC_API_KEY
"$driver" "$dir"

command -v python3 >/dev/null 2>&1 && [ -x /usr/bin/telnet ] || exit 0
cat >"$dir/server.py" <<'EOF'
import os, socket, sys
s = socket.socket()
s.settimeout(20)
s.bind(("127.0.0.1", 0))
s.listen(1)
with open(sys.argv[1] + ".tmp", "w") as f:
    f.write("%d\n" % s.getsockname()[1])
os.rename(sys.argv[1] + ".tmp", sys.argv[1])
c, _ = s.accept()
c.settimeout(20)
c.sendall(b"ready\r\n")
for line in c.makefile("rb"):
    c.sendall(b"got " + line.strip() + b"\r\n")
EOF
python3 "$dir/server.py" "$dir/port" &
server=$!
trap 'kill "$server" 2>/dev/null || true; rm -rf "$dir"' EXIT
i=0
while [ ! -f "$dir/port" ] && [ "$i" -lt 100 ]; do
	sleep 0.1
	i=$((i + 1))
done
read -r port <"$dir/port"
"$driver" "$dir" "$port"

#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 cGTP contributors
#
# Runs cgtp under valgrind, one log per process: the end-to-end tests accept
# it in place of the executable.
#
#   tests/test_web.py tools/valgrind.sh tools/mock-anthropic.py
#
# The executable is $CGTP_BIN, else builddir/src/cgtp; the tests start cgtp
# with a clean environment, so they get the default. Logs go to /tmp/cgtp-vg.*
exec /opt/valgrind/bin/valgrind -q --leak-check=full --show-leak-kinds=definite \
	--errors-for-leak-kinds=definite --log-file="${VG_LOG:-/tmp/cgtp-vg}.%p" \
	"${CGTP_BIN:-$(dirname "$0")/../builddir/src/cgtp}" "$@"

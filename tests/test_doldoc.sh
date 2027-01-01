#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 cGTP contributors
#
# usage: test_doldoc.sh TEST_DOLDOC
# The module only accepts a directory nobody else can write to.
set -eu
umask 022
root=$(mktemp -d /tmp/cgtp-doldoc-XXXXXX)
trap 'rm -rf "$root"' EXIT
chmod 755 "$root"
"$1" "$root"

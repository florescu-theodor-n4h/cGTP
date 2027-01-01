#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 cGTP contributors
#
# Build verification: fails if any project artifact is statically linked or
# if a required dependency is not linked dynamically.
#
# usage: check-dynamic.sh BUILD_DIR
set -eu

build="${1:?usage: check-dynamic.sh BUILD_DIR}"
fail=0

report() {
	echo "check-dynamic: $*" >&2
	fail=1
}

# 1. No static archives may be produced by the project (subprojects included).
if find "$build" -name '*.a' | grep -q .; then
	report "static archives found:"
	find "$build" -name '*.a' >&2
fi

needed() {
	readelf -d "$1" | sed -n 's/.*(NEEDED).*\[\(.*\)\]/\1/p'
}

require_needed() {
	artifact="$1"
	library="$2"
	if ! needed "$artifact" | grep -q "^$library"; then
		report "$artifact does not link $library dynamically"
	fi
}

exe="$build/src/cgtp"
[ -x "$exe" ] || { echo "check-dynamic: $exe not built" >&2; exit 1; }

# 2. The executable is a dynamically linked, thin bootstrap.
readelf -l "$exe" | grep -q 'INTERP' || report "$exe has no dynamic interpreter (static executable)"
require_needed "$exe" libcgtp_module.so
if nm -D --defined-only "$exe" 2>/dev/null | grep -q ' cgtp_'; then
	report "$exe defines module implementation symbols"
fi

# 3. Every module and library is a shared object with its dependencies linked dynamically.
require_needed "$build/src/cgtp_app.so" libcgtp_conversation.so
require_needed "$build/src/cgtp_app.so" libcgtp_storage.so
require_needed "$build/src/cgtp_app.so" libcgtp_api.so
require_needed "$build/src/libcgtp_storage.so" libsqlite3.so
require_needed "$build/src/libcgtp_module.so" libltdl.so
require_needed "$build/tui/cgtp_tui.so" libncursesw.so
require_needed "$build/tui/cgtp_tui.so" libprettyprint.so
require_needed "$build/providers/anthropic/cgtp_provider_anthropic.so" libcgtp_http.so
require_needed "$build/providers/libcgtp_http.so" libcurl.so
require_needed "$build/providers/openai/cgtp_provider_openai.so" libcgtp_http.so
require_needed "$build/providers/anthropic/cgtp_provider_anthropic.so" libcgtp_stream.so

for so in $(find "$build" -name '*.so' -not -path '*.p/*'); do
	readelf -h "$so" | grep -q 'Type:.*DYN' || report "$so is not a shared object"
done

# 4. The application must not reference POSIX thread or dlopen entry points directly.
for so in "$build"/src/*.so "$build"/tui/*.so "$build"/providers/*.so "$build"/providers/*/*.so "$exe"; do
	if nm -D --undefined-only "$so" 2>/dev/null | grep -Eq ' (pthread_create|dlopen)(@|$)'; then
		report "$so uses pthread_create or dlopen directly"
	fi
done

if [ "$fail" -ne 0 ]; then
	exit 1
fi
echo "check-dynamic: all artifacts are dynamically linked"

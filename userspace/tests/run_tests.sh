#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
set -eu

DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
PYTHON=${PYTHON:-python3}
RUN="$DIR/build"
CLEANUP=""

# Android shared storage (and some FUSE mounts) silently drop executable
# bits, so compiled binaries cannot be launched in place.  Copy the test
# binaries to a local temp directory when that happens.
if [ ! -x "$DIR/build/test_nextsu_core" ] || [ ! -x "$DIR/../nextsu/build/nextsu" ] || \
   [ ! -x "$DIR/../nextsud/build/nextsud" ]; then
	RUN=$(mktemp -d "${TMPDIR:-/tmp}/nextsu-tests.XXXXXX")
	CLEANUP=$RUN
	cp "$DIR/build/test_nextsu_core" "$DIR/build/test_nextsud_core" "$RUN/"
	cp "$DIR/../nextsu/build/nextsu" "$DIR/../nextsud/build/nextsud" "$RUN/"
	chmod +x "$RUN/test_nextsu_core" "$RUN/test_nextsud_core" \
		"$RUN/nextsu" "$RUN/nextsud"
	export NEXTSU_BIN="$RUN/nextsu"
	export NEXTSUD_BIN="$RUN/nextsud"
fi

cleanup() {
	if [ -n "$CLEANUP" ]; then
		rm -rf "$CLEANUP"
	fi
}
trap cleanup EXIT

"$RUN/test_nextsu_core"
"$RUN/test_nextsud_core"
"$PYTHON" "$DIR/test_daemon.py"

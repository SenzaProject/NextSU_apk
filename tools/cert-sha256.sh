#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Print the SHA-256 of the first APK Signing Block v2 certificate.
set -eu

DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
exec "${PYTHON:-python3}" "$DIR/cert_sha256.py" "$@"

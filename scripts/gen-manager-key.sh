#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Create (or reuse) the signing key for the NextSU manager APK.
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
KEYSTORE=${NEXTSU_KEYSTORE:-"$ROOT/manager/keys/manager.p12"}
PASS=${NEXTSU_KEYSTORE_PASS:-nextsu-dev-pass}
ALIAS=${NEXTSU_KEY_ALIAS:-nextsu}
DNAME=${NEXTSU_KEY_DNAME:-"CN=NextSU Manager, OU=NextSU, O=NextSU, C=ID"}

if [ -f "$KEYSTORE" ]; then
	echo "Using existing keystore: $KEYSTORE" >&2
else
	mkdir -p "$(dirname -- "$KEYSTORE")"
	echo "Generating development keystore: $KEYSTORE" >&2
	echo "For release builds set NEXTSU_KEYSTORE, NEXTSU_KEYSTORE_PASS and NEXTSU_KEY_ALIAS." >&2
	keytool -genkeypair -v \
		-keystore "$KEYSTORE" -storetype PKCS12 \
		-alias "$ALIAS" -keyalg RSA -keysize 3072 -validity 10000 \
		-storepass "$PASS" -keypass "$PASS" -dname "$DNAME" >&2
	chmod 600 "$KEYSTORE"
fi

keytool -list -v -keystore "$KEYSTORE" -storepass "$PASS" -alias "$ALIAS" |
	grep -E 'Alias name:|SHA256:' >&2 || true

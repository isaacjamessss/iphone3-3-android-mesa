#!/usr/bin/env bash
# build.sh -- rebuild the iOS 6 (armv7) helper tools. Only needed if you change the sources:
# the prebuilt binaries next to this script are what the installer copies to the phone
# (it signs them there with `ldid -S`).
# Needs an iOS 6.1 SDK and an Apple-compatible ld (cctools/ld64 port); set SDK and LD.
set -euo pipefail
cd "$(dirname "$0")"
SDK=${SDK:-$HOME/Legacy-iOS-SDKs/iPhoneOS6.1.sdk}
LD=${LD:-arm-apple-darwin11-ld}
for t in t4-hfs t4-sparseput devsize; do
    clang -target armv7-apple-ios6.0 -isysroot "$SDK" -Os -fuse-ld="$LD" -Wall "$t.c" -o "$t"
    echo "built $t"
done

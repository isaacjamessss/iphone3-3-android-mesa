#!/usr/bin/env bash
# build.sh -- rebuild Ip4Boot.app (iOS 6, armv7) into ../Ip4Boot.app. Only needed if you change
# main.m / helper.c: the prebuilt app in ../Ip4Boot.app is what the installer copies.
# Needs an iOS 6.1 SDK and an Apple-compatible ld (cctools/ld64 port); set SDK and LD.
set -euo pipefail
cd "$(dirname "$0")"
SDK=${SDK:-$HOME/Legacy-iOS-SDKs/iPhoneOS6.1.sdk}
LD=${LD:-arm-apple-darwin11-ld}
CF=(-target armv7-apple-ios6.0 -isysroot "$SDK" -Os -fuse-ld="$LD" -Wno-deprecated-declarations)
clang "${CF[@]}" -fno-objc-arc main.m -framework UIKit -framework Foundation \
    -framework CoreGraphics -framework QuartzCore -o Ip4Boot
clang "${CF[@]}" helper.c -o slate-helper
A=../Ip4Boot.app
rm -rf "$A" && mkdir "$A"
cp Ip4Boot slate-helper Info.plist icon*.png "$A/"
rm -f Ip4Boot slate-helper
echo "built $A"

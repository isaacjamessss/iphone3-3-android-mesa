#!/usr/bin/env bash
# install.sh -- put Android 4.4.2 KitKat or 5.1.1 Lollipop (mainline Linux 7.3.6 + open-source SGX535
# GPU driver) on an iPhone 4 CDMA (iPhone3,3) next to iOS 6.1.3. Run the steps in order; each one checks
# what it needs, tells you what to do next, and asks before it writes anything to the phone.
#
#   ./install.sh setup-pc      install the PC packages the installer needs (asks first)
#   ./install.sh all           do every step below in order (stops between steps): Android 4.4
#   ./install.sh all51         the same with Android 5.1
#
#   ./install.sh check         PC + phone checks (nothing is written)
#   ./install.sh partitions    phone in iOS: make sure the "Linux" partition exists (once per phone)
#   ./install.sh image         PC only: download Google's KitKat image and build the Android tree
#   ./install.sh image51       PC only: the same for Android 5.1 (the last one built is what gets flashed)
#   ./install.sh flash-image   phone in iOS: write it to the phone's "Linux" partition (~5 min)
#   ./install.sh boot-files    phone in iOS: build + install the boot files and the Ip4Boot app
#   ./install.sh first-boot    what to do on the phone (no PC needed from here on)
#
#   Later, with Android running and the cable plugged in:
#   ./install.sh adb           connect adb over the USB cable
#   ./install.sh wifi          check Wi-Fi (also: wifi restart, wifi log); see WIFI.md
#
# Settings (environment variables): SSH_PORT (default 2223), WORK (default ./work),
# SOUNDS=0 (skip the Android 4.0 ringtones download), SDK_ZIP=/path/to/armeabi-v7a-19_r05.zip
# or SDK51_ZIP=/path/to/armeabi-v7a-22_r02.zip (use a zip you already have), KEEP_APPS="Browser Email"
# (apps the image step would remove), LIGHT=1 (5.1: keep the white Settings), REAL_MAC=0 (use the placeholder Wi-Fi MAC 02:1a:11:00:00:01).
set -euo pipefail
cd "$(dirname "$0")"
S=$PWD/scripts

case "${1:-help}" in
    setup-pc)    exec bash "$S/setup-pc.sh" ;;
    all)         exec bash "$S/all.sh" 4.4 ;;
    all51)       exec bash "$S/all.sh" 5.1 ;;
    check)       exec bash "$S/check.sh" ;;
    partitions)  exec bash "$S/partitions.sh" ;;
    image)       exec bash "$S/build-image.sh" 4.4 ;;
    image51)     exec bash "$S/build-image.sh" 5.1 ;;
    flash-image) exec bash "$S/flash-image.sh" ;;
    boot-files)  exec bash "$S/boot-files.sh" ;;
    first-boot)  exec bash "$S/first-boot.sh" ;;
    adb)         exec bash "$S/adb-connect.sh" ;;
    wifi)        shift; exec bash "$S/wifi.sh" "$@" ;;
    *)           sed -n '2,25p' "$0" | sed 's/^# \{0,1\}//' ;;
esac

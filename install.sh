#!/usr/bin/env bash
# install.sh -- put Android 4.4.2 KitKat (mainline Linux 7.3.6 + open-source SGX535 GPU driver)
# on an iPhone 4 CDMA (iPhone3,3) next to iOS 6.1.3. Run the steps in order; each one checks
# what it needs, tells you what to do next, and asks before it writes anything to the phone.
#
#   ./install.sh setup-pc      install the PC packages the installer needs (asks first)
#   ./install.sh all           do every step below in order (stops between steps)
#
#   ./install.sh check         PC + phone checks (nothing is written)
#   ./install.sh partitions    phone in iOS: make sure the "Linux" partition exists (once per phone)
#   ./install.sh image         PC only: download Google's KitKat image and build the Android tree
#   ./install.sh flash-image   phone in iOS: write Android to the phone's "Linux" partition (~5 min)
#   ./install.sh boot-files    phone in iOS: build + install the boot files and the Ip4Boot app
#   ./install.sh first-boot    what to do on the phone (no PC needed from here on)
#
#   Later, with Android running and the cable plugged in:
#   ./install.sh adb           connect adb over the USB cable
#   ./install.sh wifi          check Wi-Fi (also: wifi restart, wifi log); see WIFI.md
#
# Settings (environment variables): SSH_PORT (default 2223), WORK (default ./work),
# SOUNDS=0 (skip the Android 4.0 ringtones download), SDK_ZIP=/path/to/armeabi-v7a-19_r05.zip
# (use a zip you already have), REAL_MAC=0 (use the placeholder Wi-Fi MAC 02:1a:11:00:00:01).
set -euo pipefail
cd "$(dirname "$0")"
S=$PWD/scripts

case "${1:-help}" in
    setup-pc)    exec bash "$S/setup-pc.sh" ;;
    all)         exec bash "$S/all.sh" ;;
    check)       exec bash "$S/check.sh" ;;
    partitions)  exec bash "$S/partitions.sh" ;;
    image)       exec bash "$S/build-image.sh" ;;
    flash-image) exec bash "$S/flash-image.sh" ;;
    boot-files)  exec bash "$S/boot-files.sh" ;;
    first-boot)  exec bash "$S/first-boot.sh" ;;
    adb)         exec bash "$S/adb-connect.sh" ;;
    wifi)        shift; exec bash "$S/wifi.sh" "$@" ;;
    *)           sed -n '2,22p' "$0" | sed 's/^# \{0,1\}//' ;;
esac

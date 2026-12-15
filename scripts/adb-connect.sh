#!/usr/bin/env bash
# adb-connect.sh (./install.sh adb) -- with Android running and the USB cable plugged in: set up the USB
# network to the phone (PC 192.168.7.1, phone 192.168.7.2) and connect adb. Asks for your PC password
# once (to give the USB network card its address). Safe to run as often as you like.
set -euo pipefail
. "$(dirname "$0")/lib.sh"
need adb "adb (Debian/Ubuntu: adb, Arch/Fedora: android-tools) -- or run ./install.sh setup-pc"
need ip  "iproute2"

PHONE=192.168.7.2; PC=192.168.7.1

if adb connect "$PHONE:5555" 2>/dev/null | grep -q -E "connected to|already connected" &&
   adb -s "$PHONE:5555" shell true 2>/dev/null; then
    info "adb: connected to the phone ($PHONE:5555)"; exit 0
fi

say "Looking for the phone's USB network card"
ifc=""
for i in $(seq 30); do
    for n in /sys/class/net/*; do
        d=$(readlink -f "$n/device/driver" 2>/dev/null || true)
        case "${d##*/}" in cdc_ether|cdc_ncm|cdc_eem|rndis_host) ifc=${n##*/}; break 2 ;; esac
    done
    [ "$i" = 1 ] && info "waiting (Android must be running, cable plugged in) ..."
    sleep 2
done
[ -n "$ifc" ] || die "no USB network card from the phone. Is Android running (lock screen visible)? Replug the cable and run ./install.sh adb again."
info "found: $ifc"

if ! ip -4 addr show dev "$ifc" | grep -q "$PC/"; then
    info "giving $ifc the address $PC (asks for your PC password)"
    sudo ip addr add "$PC/24" dev "$ifc" 2>/dev/null || true
fi
sudo ip link set "$ifc" up
# NetworkManager sometimes grabs the new card and removes the address: tell it to leave it alone.
command -v nmcli >/dev/null && sudo nmcli device set "$ifc" managed no 2>/dev/null || true
sudo ip addr add "$PC/24" dev "$ifc" 2>/dev/null || true

for i in $(seq 15); do
    ping -c1 -W1 "$PHONE" >/dev/null 2>&1 && break; sleep 1
done
adb connect "$PHONE:5555" >/dev/null 2>&1 || true
adb -s "$PHONE:5555" shell true 2>/dev/null ||
    die "the phone answers no adb on $PHONE:5555. Wait a minute after the lock screen appears and try again."
info "adb: connected. Use: adb -s $PHONE:5555 shell   (or just 'adb shell' if no other device is attached)"

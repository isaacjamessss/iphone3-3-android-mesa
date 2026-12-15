#!/usr/bin/env bash
# wifi.sh (./install.sh wifi [status|restart|log]) -- check and fix Wi-Fi from the PC while Android runs
# (USB cable plugged in). Connecting to a network is done on the phone: Settings > Wi-Fi (see WIFI.md).
#
#   ./install.sh wifi            same as "status": is the driver up, firmware present, connected, internet?
#   ./install.sh wifi restart    turn Wi-Fi off and on again (same as the switch in Settings)
#   ./install.sh wifi log        save every Wi-Fi log from the phone to work/wifi-logs-<time>/
set -euo pipefail
. "$(dirname "$0")/lib.sh"

case "${1:-status}" in status|restart|log) ;; *) sed -n '2,7p' "$0" | sed 's/^# \{0,1\}//'; exit 1 ;; esac
bash "$REPO/scripts/adb-connect.sh"
A="adb -s 192.168.7.2:5555"
sh_() { $A shell "$@" 2>/dev/null | tr -d '\r'; }
B=/t4/busybox

case "${1:-status}" in
status)
    say "Wi-Fi status"
    bad=0
    if sh_ "[ -s /system/etc/firmware/fw_bcm4329.bin ] && echo y" | grep -q y; then info "firmware:          present"
    else info "firmware:          MISSING -> run ./install.sh flash-image again (phone in iOS)"; bad=1; fi
    if sh_ "grep -q '^macaddr=' /system/etc/firmware/nvram.txt && echo y" | grep -q y; then info "MAC address:       set"
    else info "MAC address:       MISSING -> run ./install.sh flash-image again"; bad=1; fi
    info "driver loader:     $(sh_ getprop init.svc.t4-wifi) (stopped = finished, that is normal)"
    if sh_ "[ -e /sys/class/net/wlan0 ] && echo y" | grep -q y; then info "wlan0 (Wi-Fi card): present"
    else
        info "wlan0 (Wi-Fi card): MISSING -> the driver did not start the chip. Try: ./install.sh wifi restart;"
        info "                    if it stays missing, reboot Android (the chip only resets on a reboot)"; bad=1
    fi
    info "supplicant:        $(sh_ getprop init.svc.wpa_supplicant)"
    ipaddr=$(sh_ "$B ip -4 addr show wlan0 | $B awk '/inet /{print \$2}'")
    if [ -n "$ipaddr" ]; then
        info "connected:         yes ($ipaddr)"
        if sh_ "$B ping -c1 -W3 8.8.8.8 >/dev/null && echo y" | grep -q y; then info "internet:          ok"
        else info "internet:          NO (connected to the router, but no internet through it)"; bad=1; fi
    else
        info "connected:         no -> on the phone: Settings > Wi-Fi, switch on, tap your network, type the password"
    fi
    echo
    [ "$bad" = 0 ] && echo "Wi-Fi looks fine." || echo "See WIFI.md for what to do about the items above."
    ;;
restart)
    say "Restarting Wi-Fi"
    sh_ "svc wifi disable"; sleep 3; sh_ "svc wifi enable"
    info "done; give it ~30 s, then: ./install.sh wifi"
    ;;
log)
    D=$WORK/wifi-logs-$(date +%Y%m%d-%H%M%S); mkdir -p "$D"
    sh_ "cat /t4/wifi/wifi-try.log" > "$D/wifi-try.log" || true
    sh_ "dmesg" | grep -i -E "brcm|t4-wifi|t4dl|sdhci|wlan|cfg80211" > "$D/dmesg-wifi.txt" || true
    sh_ "logcat -d -s wpa_supplicant WifiStateMachine WifiService WifiHW" > "$D/logcat-wifi.txt" || true
    sh_ "getprop" | grep -i -E "wifi|wlan|supplicant|dhcp" > "$D/props.txt" || true
    # MAC addresses (yours and your router's) are blanked out; nvram.txt (holds your MAC) is never collected
    sed -i -E 's/([0-9a-fA-F]{2}[:-]){5}[0-9a-fA-F]{2}/xx:xx:xx:xx:xx:xx/g' "$D"/*
    say "Saved to $D"
    info "(MAC addresses are blanked; your network name may appear. No passwords are collected.)"
    ;;
*) sed -n '2,7p' "$0" | sed 's/^# \{0,1\}//'; exit 1 ;;
esac

#!/t4ram/busybox sh
# iPhone 4 (mainline 7.3.6 + KitKat): load the Wi-Fi stack (sdhci-t4 + brcmfmac, BCM4329).
# Usage (root):  t4-wifi-load.sh [MODDIR]        MODDIR default /data/local/tmp/wifi
# Logs to the kernel log; every attempt's kernel log is also appended to $MODDIR/wifi-try.log.
#
# Firmware: brcmfmac wants brcm/brcmfmac4329-sdio.{bin,txt}. The phone already has the Apple
# 4.221.90.5 firmware + nvram WITH its own macaddr in /system/etc/firmware/{fw_bcm4329.bin,nvram.txt};
# they are copied (MAC never leaves the phone) to /data/misc/wifi/firmware/brcm and the kernel's
# firmware search path is pointed there (firmware_class.path, tried before /lib/firmware).
#
# Debug variants (round 3, 2026-12-14): if the first attempt (variant A = defaults + $T4_BRCMF_PARAMS /
# $T4_SDHCI_PARAMS) gives no wlan0, the variants in $T4_VARIANTS (default "B C D E") are tried one
# after another by rmmod/insmod sdhci-t4 (chip reset), but ONLY while the chip stays readable:
#   stop on wlan0 (success), on "t4dl RESULT download-ok" without wlan0 (later stage, variants do not
#   matter), on "t4dl RESULT attach-failed" / "READS WRONG" (chip not readable -> reboot needed),
#   or when an attempt produces no RESULT line within 90 s.
#   B: t4_dl_force_alp=1   C: ramrw_chunk=64 (byte mode)   D: sdhci max_hz=12000000
#   E: upstream sequence (t4_d11_reset=1 t4_upstream_attach=1 t4_dl_passive=0)
# T4_VARIANTS="" disables the retries.
BB=/t4ram/busybox; [ -x $BB ] || BB=/t4/busybox
M=${1:-/data/local/tmp/wifi}
FW=/data/misc/wifi/firmware
LOG=$M/wifi-try.log
VARIANTS=${T4_VARIANTS-B C D E}
P=/sys/module/brcmfmac/parameters
loaded() { $BB grep -q "^$1 " /proc/modules; }
kmsg() { echo "t4-wifi: $*" > /dev/kmsg; echo "t4-wifi: $*"; }
load() { # name file [params...]
	n=$1; f=$2; shift 2
	if loaded $n; then echo "t4-wifi: $n already loaded"; return 0; fi
	kmsg "insmod $f $*"
	$BB insmod $M/$f "$@" || { kmsg "insmod $f FAILED"; exit 1; }
}

$BB mkdir -p $FW/brcm
for p in "fw_bcm4329.bin brcmfmac4329-sdio.bin" "nvram.txt brcmfmac4329-sdio.txt"; do
	set -- $p
	[ -s $FW/brcm/$2 ] || $BB cp /system/etc/firmware/$1 $FW/brcm/$2 || { echo "t4-wifi: no /system/etc/firmware/$1"; exit 1; }
done
$BB grep -q '^macaddr=' $FW/brcm/brcmfmac4329-sdio.txt || echo "t4-wifi: WARNING nvram has no macaddr= (firmware will not start the radio)"
echo -n $FW > /sys/module/firmware_class/parameters/path

# wait for the outcome of attempt $1; prints one of: wlan0 later fail unreadable timeout
outcome() {
	v=$1; t=0; res=timeout
	while [ $t -lt 90 ]; do
		[ -e /sys/class/net/wlan0 ] && { res=wlan0; break; }
		chunk=$($BB dmesg | $BB sed -n "/t4-wifi: === variant $v ===/,\$p")
		if echo "$chunk" | $BB grep -q "t4dl RESULT attach-failed"; then res=unreadable; break; fi
		if echo "$chunk" | $BB grep -q "t4dl RESULT download-failed"; then res=fail; break; fi
		if echo "$chunk" | $BB grep -q "t4dl RESULT download-ok"; then
			for i in $($BB seq 30); do [ -e /sys/class/net/wlan0 ] && break; $BB sleep 1; done
			[ -e /sys/class/net/wlan0 ] && res=wlan0 || res=later
			break
		fi
		$BB sleep 1; t=$((t + 1))
	done
	# a read-check that failed and was not repaired = chip not readable
	if [ $res = fail ] && echo "$chunk" | $BB grep -q "READS WRONG" &&
	   ! echo "$chunk" | $BB grep -q "reads FIXED"; then res=unreadable; fi
	$BB dmesg | $BB sed -n "/t4-wifi: === variant $v ===/,\$p" >> $LOG
	echo $res
}

echo "=== t4-wifi-load $(date) ===" >> $LOG
load cfg80211 cfg80211.ko
load brcmutil brcmutil.ko
# sdio_idletime=0: never clock the dongle down when idle (iDroid dhd_idletime=0 fix)
load brcmfmac brcmfmac.ko sdio_idletime=0 f2_blksz_4329=512 ${T4_BRCMF_PARAMS}
# vendor module must be present BEFORE the card shows up (no modprobe on Android)
load brcmfmac_wcc brcmfmac-wcc.ko
if loaded sdhci_t4; then
	echo "t4-wifi: sdhci_t4 already loaded"
	[ -e /sys/class/net/wlan0 ] && exit 0
	exit 1
fi
kmsg "=== variant A ==="
# last: powers/resets the BCM4329 and adds the SDIO host -> card -> brcmfmac probe
load sdhci_t4 sdhci-t4.ko ${T4_SDHCI_PARAMS}
r=$(outcome A); kmsg "variant A -> $r"

for v in $VARIANTS; do
	[ "$r" = fail ] || break
	# back to defaults, then the variant's brcmfmac parameters
	echo 0 > $P/t4_dl_force_alp; echo 2048 > $P/ramrw_chunk; echo 0 > $P/t4_d11_reset
	echo 0 > $P/t4_upstream_attach; echo 1 > $P/t4_dl_passive
	sp=""
	case $v in
	B) echo 1 > $P/t4_dl_force_alp ;;
	C) echo 64 > $P/ramrw_chunk ;;
	D) sp="max_hz=12000000" ;;
	E) echo 1 > $P/t4_d11_reset; echo 1 > $P/t4_upstream_attach; echo 0 > $P/t4_dl_passive ;;
	*) kmsg "unknown variant $v"; continue ;;
	esac
	$BB rmmod sdhci_t4 || { kmsg "rmmod sdhci_t4 failed"; break; }
	$BB sleep 1
	kmsg "=== variant $v ==="
	$BB insmod $M/sdhci-t4.ko reset_ms=500 ${T4_SDHCI_PARAMS} $sp || { kmsg "insmod sdhci-t4 FAILED"; break; }
	r=$(outcome $v); kmsg "variant $v -> $r"
done

if [ -e /sys/class/net/wlan0 ]; then
	kmsg "wlan0 up ($(cat /sys/class/net/wlan0/address 2>/dev/null))"
	setprop wifi.interface wlan0 2>/dev/null
	exit 0
fi
kmsg "no wlan0 (last outcome: $r); log in $LOG"
exit 1

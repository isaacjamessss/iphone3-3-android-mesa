#!/t4/busybox sh
# Root side of the lights HAL (lights.samsungs5l8930.so = ICS lights.apple.so): brightness 0..255 from the
# FIFO /dev/t4-backlight -> PMU backlight (ICS-proven registers): level 0..2047 -> 0x66 (level>>3), 0x67 (level&7),
# 0x68 = 0x15 on / 0 off. pmutool takes /dev/.pmutool.lock (shared with the audio scripts).
B=/t4/busybox; F=/dev/t4-backlight; PT=/t4/pmutool
[ -p $F ] || $B mkfifo -m 0660 $F
$B chown 1000:1000 $F
exec 3<>$F   # keep a writer open so reads never see EOF
last=-1
while read b <&3; do
    case "$b" in ''|*[!0-9]*) continue;; esac
    [ "$b" = "$last" ] && continue
    if [ "$b" -eq 0 ]; then
        $PT w 0x68 0 >/dev/null
    else
        l=$(( 300 + b * 1747 / 255 ))   # floor 300: Android min (20) stays visible
        $PT w 0x66 $(( l >> 3 )) >/dev/null
        $PT w 0x67 $(( l & 7 )) >/dev/null
        [ "$last" -le 0 ] && $PT w 0x68 0x15 >/dev/null
    fi
    last=$b
done

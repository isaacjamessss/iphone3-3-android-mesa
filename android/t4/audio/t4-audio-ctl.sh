#!/t4/busybox sh
# Root helper: reads "hp"/"spk" lines from the world-writable FIFO /dev/t4-audio-ctl (AudioRoute app,
# the HAL with persist.t4.audio.autoroute=1, or `echo hp > /dev/t4-audio-ctl` from adb shell) and re-runs
# the route script. Current route: /dev/t4-audio-route.
B=/t4/busybox; F=/dev/t4-audio-ctl
[ -p $F ] || $B mkfifo $F
$B chmod 666 $F
exec 3<> $F
while read -r r <&3; do
    case "$r" in hp|spk) $B sh /t4/audio/t4-audio-route.sh "$r" ;; esac
done

#!/t4ram/busybox sh
# t4-firstboot: once, after the first complete start of Android 5.1. Apps and the interface are drawn at 320x480 (density
# 160) and scaled to the 640x960 screen: a quarter of the pixels, which is what makes this GPU fast enough. Android keeps
# the setting in /data; the interface must start again once so that the status bar takes the new sizes.
# Full resolution again: adb shell "wm size reset; wm density reset", then restart the phone.
# Do this step again: adb shell rm /data/local/.t4-firstboot
B=/t4ram/busybox; F=/data/local/.t4-firstboot
[ -e $F ] && exit 0
$B sleep 5
/system/bin/wm size 320x480
/system/bin/wm density 160
$B sleep 10
/system/bin/wm size | $B grep -q 'Override size: 320x480' || { echo "t4-firstboot: wm size did not take, next start tries again" > /dev/kmsg; exit 1; }
$B touch $F; $B sync
echo "t4-firstboot: 320x480, restarting the interface once" > /dev/kmsg
/system/bin/setprop sys.boot_completed 0
/system/bin/stop; $B sleep 2; /system/bin/start

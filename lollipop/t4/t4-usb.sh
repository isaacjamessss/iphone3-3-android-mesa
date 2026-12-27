#!/t4ram/busybox sh
# t4-usb: MTP + network (adb on TCP 5555 over it) through the initrd's /t4/t4-gadget.sh. Never when the root is served over that
# same USB network (NBD boot): switching the gadget would pull the disk.
B=/t4ram/busybox
[ "$($B cat /sys/block/nbd0/size 2>/dev/null || echo 0)" = 0 ] || { echo "t4-usb: root on NBD, gadget left alone" > /dev/kmsg; [ "$1" = watch ] && while :; do $B sleep 3600; done; exit 0; }
[ -f /t4/t4-gadget.sh ] || exit 1
exec $B sh /t4/t4-gadget.sh "$1"

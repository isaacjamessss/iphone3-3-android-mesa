#!/t4ram/busybox sh
# t4-bt (2026-12-16): hand the Bluetooth rfkill switch and the uart3 tty (t4bt.ko) to the bluetooth user.
# /dev/ttyBT = whichever ttySACn samsung_tty gave 82800000.serial (ttySAC1 at boot; higher after a reload)
B=/t4ram/busybox
for r in /sys/class/rfkill/rfkill*; do
  [ "$(cat $r/type 2>/dev/null)" = bluetooth ] || continue
  $B chown 1002:1002 $r/state $r/soft; $B chmod 0660 $r/state $r/soft
done
for i in 1 2 3 4 5 6 7 8 9 10; do
  T=$($B ls /sys/bus/platform/devices/82800000.serial/*/*/tty /sys/bus/platform/devices/82800000.serial/tty 2>/dev/null | $B grep ttySAC | $B head -1); [ -n "$T" ] && [ -e /dev/$T ] && break; $B sleep 0.5
done
[ -n "$T" ] || { echo "t4-bt: no uart3 tty" > /dev/kmsg; exit 1; }
$B chown 1002:3008 /dev/$T; $B chmod 0660 /dev/$T; $B ln -sf /dev/$T /dev/ttyBT
echo "t4-bt: rfkill + /dev/$T (/dev/ttyBT) -> bluetooth" > /dev/kmsg

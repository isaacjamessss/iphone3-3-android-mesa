#!/t4ram/busybox sh
# t4-flip: zero-copy scanout setup (2026-12-14): the t4flip module + the CMA dma-heap node gralloc allocates from
B=/t4ram/busybox
[ -e /dev/t4flip ] || insmod /t4/t4flip-async.ko
[ -e /dev/t4flip ] || $B sleep 1
[ -e /dev/t4flip ] || insmod /t4/t4flip.ko
$B mkdir -p /dev/dma_heap
[ -e /dev/dma_heap/default_cma_region ] || $B mknod /dev/dma_heap/default_cma_region c $($B cut -d: -f1 /sys/class/dma_heap/default_cma_region/dev) $($B cut -d: -f2 /sys/class/dma_heap/default_cma_region/dev)
chmod 755 /dev/dma_heap
chmod 666 /dev/dma_heap/default_cma_region /dev/t4flip
# 2026-12-23: lock screen clock cut off at 320x480 (keyguard_security_height 345 -> 322dp); only over the stock file
K=/system/priv-app/Keyguard.apk
[ -f /t4/Keyguard-t4.apk ] && [ "$($B stat -c %s $K)" = 1741079 ] && $B mount --bind /t4/Keyguard-t4.apk $K

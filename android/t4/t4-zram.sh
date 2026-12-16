#!/t4ram/busybox sh
# t4-zram (2026-12-15): 192 MB lz4 compressed swap. Added with ART (KK experimental): its boot-image compile
# (dex2oat ~225 MB RSS) only just fits the 471 MB of RAM. lz4, not zstd (CPU). Off: rm /t4/zram-on.
B=/t4ram/busybox
[ -e /t4/zram-on ] || exit 0
[ -e /sys/block/zram0 ] || exit 1
grep -q zram0 /proc/swaps && exit 0
echo lz4 > /sys/block/zram0/comp_algorithm
echo 192M > /sys/block/zram0/disksize
$B mkswap /dev/block/zram0 >/dev/null && $B swapon /dev/block/zram0

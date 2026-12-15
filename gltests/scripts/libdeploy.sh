# libdeploy.sh NAME...: install /t4ram/NAME.new as /t4/NAME (previous kept as /t4/NAME.prev), rebind every
# /system/lib bind mount of NAME to it, restart the framework. NAME e.g. libEGL_t4sgx.so libgallium-26.2.5.so
B=/t4ram/busybox
stop; sleep 3
for n in "$@"; do
  [ -f /t4ram/$n.new ] || { echo "no /t4ram/$n.new"; continue; }
  $B cp /t4/$n /t4/$n.prev 2>/dev/null
  $B cp /t4ram/$n.new /t4/$n.tmp && $B mv /t4/$n.tmp /t4/$n && chmod 644 /t4/$n
  for m in $(mount | $B awk -v n="/$n" '$2 ~ n"$" {print $2}'); do $B umount $m; $B mount --bind /t4/$n $m; done
  echo "$n $($B md5sum /t4/$n | $B cut -c1-8)"
done
sync; start

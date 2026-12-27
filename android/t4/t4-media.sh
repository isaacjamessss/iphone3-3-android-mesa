#!/t4ram/busybox sh
# t4-media (2026-12-16): emulated storage layout. Old layout = files flat in /data/media (one FUSE card);
# KitKat emulated = per-user /data/media/0 (obb stays shared in /data/media/obb). Moves once, then starts FUSE.
B=/t4ram/busybox; M=/data/media
$B mkdir -p $M/0 $M/obb; $B chown 1023:1023 $M/0 $M/obb; $B chmod 770 $M/0 $M/obb
for e in $M/* $M/.[!.]*; do
  [ -e "$e" ] || continue; n=${e##*/}
  case "$n" in 0|obb|legacy) continue;; esac
  if [ -e "$M/0/$n" ]; then $B cp -a "$e/." "$M/0/$n/" 2>/dev/null && $B rm -rf "$e"; else $B mv "$e" "$M/0/"; fi
  echo "t4-media: moved $n into $M/0" > /dev/kmsg
done
# old single-card paths -> emulated legacy (init's symlink does not replace existing entries)
for l in /sdcard /mnt/sdcard; do
  [ "$($B readlink $l)" = /storage/emulated/legacy ] || { $B rm -f $l; $B ln -s /storage/emulated/legacy $l; }
done
if [ -d /storage/sdcard ] && [ ! -L /storage/sdcard ] && ! $B mountpoint -q /storage/sdcard; then
  $B rmdir /storage/sdcard && $B ln -s /storage/emulated/legacy /storage/sdcard
fi
/system/bin/start t4-sdcard

B=/t4ram/busybox; SF=$($B pidof surfaceflinger)
m(){ t=0; for f in /proc/$SF/fd/*; do case "$($B readlink $f)" in *renderD*) v=$($B awk '/drm-total/{print $2}' /proc/$SF/fdinfo/${f##*/}); t=$((t+v));; esac; done; echo "$1 SF drm $((t/2048)) MB  $($B awk '/Unevictable/{print $2/1024}' /proc/meminfo) MB unevict  sfmaps $($B grep -c dmabuf /proc/$SF/maps)"; }
m start
for i in 1 2 3; do kill $($B pidof com.android.systemui); sleep 12; m "sysui kill $i"; done

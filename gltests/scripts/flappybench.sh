# fb.sh TAG : one Flappy gameplay run with timing
B=/t4/busybox; T=/data/local/tmp/tdrag; O=/data/local/tmp/fb-$1; mkdir -p $O
echo 0 > /proc/sys/kernel/kptr_restrict
svc power stayon usb
logcat -c; $B dmesg -c > $O/dmesg.pre
am force-stop com.dotgears.flappybird; monkey -p com.dotgears.flappybird -c android.intent.category.LAUNCHER 1 >/dev/null 2>&1; sleep 14
$T 180 740 180 740 60; sleep 2; $T 320 400 320 400 40; sleep 0.5
dumpsys SurfaceFlinger --latency-clear >/dev/null
echo 300 > /sys/module/powervr_sgx/parameters/lat_report
(for i in 1 2 3 4 5 6 7 8 9 10 11 12 13 14; do $T 320 400 320 400 40; sleep 0.35; done) &
sleep 0.5; $B head -1 /proc/stat > $O/stat0; $B cat /proc/interrupts > $O/irq0
[ -n "$2" ] && /data/local/tmp/sprof 4 >/dev/null || sleep 4
$B head -1 /proc/stat > $O/stat1; $B cat /proc/interrupts > $O/irq1
dumpsys SurfaceFlinger --latency SurfaceView > $O/lat
wait
echo 0 > /sys/module/powervr_sgx/parameters/lat_report
/data/local/tmp/scanpeek > $O/scan.raw 2>$O/scan.err
dumpsys SurfaceFlinger > $O/sf.txt
logcat -d > $O/logcat; $B dmesg > $O/dmesg
[ -n "$2" ] && { cp /data/local/tmp/sprof.txt $O/; for p in $($B pidof com.dotgears.flappybird) $($B pidof surfaceflinger); do echo "== $p $(cat /proc/$p/cmdline)"; $B grep " r-xp " /proc/$p/maps; done > $O/maps; $B cat /proc/kallsyms > $O/kallsyms; $B ps -T > $O/ps 2>/dev/null; }
$B awk 'NF==3 && $2>0 && $2<1e18 {n++; if(l){d=($2-l)/1e6; h[int(d/16.68+0.5)]++} if(!f)f=$2; l=$2; r+=($2-$1); q+=($3-$1)} END {printf "fps %.1f (%d frames)  desired->present %.1f ms  desired->ready %.1f ms\nvsyncs:", (n-1)/((l-f)/1e9), n, r/n/1e6, q/n/1e6; for(i=0;i<12;i++) if(h[i]) printf " %d:%d", i,h[i]; print ""}' $O/lat
$B head -1 $O/lat
$B awk 'NR==1{for(i=2;i<9;i++)a[i]=$i} NR==2{for(i=2;i<9;i++){d[i]=$i-a[i];s+=d[i]} printf "cpu%% user %d nice %d sys %d idle %d iow %d irq %d sirq %d\n",100*d[2]/s,100*d[3]/s,100*d[4]/s,100*d[5]/s,100*d[6]/s,100*d[7]/s,100*d[8]/s}' $O/stat0 $O/stat1

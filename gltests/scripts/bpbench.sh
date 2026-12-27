B=/t4/busybox; P=com.differencetenderwhite.skirt; T=/data/local/tmp/tdrag
run() { am force-stop $P; sleep 2; logcat -c; monkey -p $P -c android.intent.category.LAUNCHER 1 >/dev/null 2>&1; t0=$($B cut -d. -f1 /proc/uptime)
for i in $($B seq 30); do sleep 2; logcat -d | $B grep -q loadingFinished && break; done; echo "=== $1: loaded after ~$(( $($B cut -d. -f1 /proc/uptime)-t0 )) s"; sleep 12
(for i in 1 2 3; do $T 320 790 320 600 700; $T 320 600 320 790 700; done) & dumpsys SurfaceFlinger --latency-clear; $B head -1 /proc/stat >/data/local/tmp/s; sleep 5; $B head -1 /proc/stat >>/data/local/tmp/s
dumpsys SurfaceFlinger --latency SurfaceView | $B awk 'NF==3&&$2>0&&$2<1e18{n++;r+=$2-$1;if(!f)f=$2;l=$2}END{printf "dragging: fps %.1f, queue->screen %.1f ms\n",(n-1)/((l-f)/1e9),r/n/1e6}'; wait
$B awk 'NR==1{for(i=2;i<9;i++)a[i]=$i}NR==2{for(i=2;i<9;i++){d[i]=$i-a[i];s+=d[i]}printf "cpu user %d sys %d idle %d\n",100*d[2]/s,100*d[4]/s,100*d[5]/s}' /data/local/tmp/s
$B grep -E "MemFree|SwapFree" /proc/meminfo | $B tr -s " " | $B tr "\n" " "; G=$($B pidof $P); dumpsys meminfo $G | $B grep -E "TOTAL" | $B head -1; $B ls /proc/$G/task | $B wc -l; }
L=/system/lib/libgallium-26.2.5.so; am force-stop $P; $B mount --bind /data/local/tmp/newgl/libgallium-26.2.5.so $L; $B md5sum $L
for v in 0 1 0 1; do setprop debug.mesa.sgx.perf.mul8 $v; echo 60 > /sys/module/powervr_sgx/parameters/lat_report; run "mul8 $v"; $B dmesg | $B grep "completion lat" | $B tail -1 | $B cut -c52-125; done
echo 0 > /sys/module/powervr_sgx/parameters/lat_report; setprop debug.mesa.sgx.perf.mul8 ""; /data/local/tmp/scanpeek; $B dmesg | $B grep -iE "sgx.*(fault|reset|lost)" | $B tail -3

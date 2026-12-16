# bench.sh: shade fps (StatusBar), launcher page swipe fps, Settings cold-ish launch time
B=/t4ram/busybox
lat(){ dumpsys SurfaceFlinger --latency "$1" | $B awk 'NR>1 && $2>0 && $2<9e18 {t=$2/1e6; if(p){d=t-p; if(d<300){s+=d;n++; if(d>m)m=d}} p=t; f++} END{printf "%d frames, %.1f fps, worst %.0f ms\n", f, n?1000*n/s:0, m}'; }
input keyevent 3; sleep 2
for i in 1 2; do /t4ram/tdrag 320 4 320 820 120; $B usleep 150000; /t4ram/tdrag 320 820 320 4 120; $B usleep 300000; done
dumpsys SurfaceFlinger --latency-clear StatusBar >/dev/null
for i in $($B seq 1 6); do /t4ram/tdrag 320 4 320 820 120; $B usleep 150000; /t4ram/tdrag 320 820 320 4 120; $B usleep 150000; done
echo "shade:    $(lat StatusBar)"
L=$(dumpsys SurfaceFlinger --list | $B grep -m1 Launcher)
dumpsys SurfaceFlinger --latency-clear "$L" >/dev/null
for i in $($B seq 1 4); do /t4ram/tdrag 560 500 80 500 120; $B usleep 400000; /t4ram/tdrag 80 500 560 500 120; $B usleep 400000; done
echo "launcher: $(lat "$L")"
am force-stop com.android.settings; sleep 1
echo "settings launch: $(am start -W -n com.android.settings/.Settings | $B grep TotalTime)"
sleep 1; input keyevent 3
$B awk '/MemFree|Unevict/{printf "%s %d  ", $1, $2/1024}' /proc/meminfo; echo

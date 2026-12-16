# shade.sh [SLOTS]: restart SystemUI with that slot count, then shade fps x2
B=/t4ram/busybox
lat(){ dumpsys SurfaceFlinger --latency "$1" | $B awk 'NR>1 && $2>0 && $2<9e18 {t=$2/1e6; if(p){d=t-p; if(d<300){s+=d;n++; if(d>m)m=d}} p=t; f++} END{printf "%d frames, %.1f fps, worst %.0f ms", f, n?1000*n/s:0, m}'; }
if [ -n "$1" ]; then setprop debug.mesa.sgx.slots $1; kill $($B pidof com.android.systemui); sleep 15; fi
for r in 1 2 3; do
for i in 1 2; do /t4ram/tdrag 320 4 320 820 120; $B usleep 150000; /t4ram/tdrag 320 820 320 4 120; $B usleep 300000; done
dumpsys SurfaceFlinger --latency-clear StatusBar >/dev/null
for i in $($B seq 1 6); do /t4ram/tdrag 320 4 320 820 120; $B usleep 150000; /t4ram/tdrag 320 820 320 4 120; $B usleep 150000; done
echo "slots $(getprop debug.mesa.sgx.slots) run $r: $(lat StatusBar)"
done

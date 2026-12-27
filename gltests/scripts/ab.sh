# ab.sh N : N puzzle runs + 3 Flappy runs, compact lines
B=/t4/busybox; P=com.differencetenderwhite.skirt; T=/data/local/tmp/tdrag
H='NF==3&&$2>0&&$2<1e18{n++;r+=$2-$1;if(l){d=($2-l)/1e6;if(d>40)s++;if(d>60)w++;if(d>m)m=d}if(!f)f=$2;l=$2}END{printf "fps %.1f delay %.1f ms, frames >40ms %d >60ms %d worst %.0f ms (of %d)\n",(n-1)/((l-f)/1e9),r/n/1e6,s,w,m,n}'
for i in $($B seq $1); do am force-stop $P; sleep 3; logcat -c; monkey -p $P -c android.intent.category.LAUNCHER 1 >/dev/null 2>&1; for k in $($B seq 30); do sleep 2; logcat -d | $B grep -q loadingFinished && break; done; sleep 25
 (for j in 1 2 3 4; do $T 320 790 320 600 700; $T 320 600 320 790 700; done) & sleep 0.5; dumpsys SurfaceFlinger --latency-clear; sleep 5; echo "puzzle $i: $(dumpsys SurfaceFlinger --latency SurfaceView | $B awk "$H")"; wait; done; am force-stop $P
F=com.dotgears.flappybird
for i in 1 2 3; do am force-stop $F; sleep 1; monkey -p $F -c android.intent.category.LAUNCHER 1 >/dev/null 2>&1; sleep 14; $T 180 740 180 740 60; sleep 2; $T 320 400 320 400 40; sleep 0.5; dumpsys SurfaceFlinger --latency-clear
 (for j in 1 2 3 4 5 6 7 8 9; do $T 320 400 320 400 40; sleep 0.35; done) & sleep 3; echo "flappy $i: $(dumpsys SurfaceFlinger --latency SurfaceView | $B awk "$H")"; wait; done; am force-stop $F

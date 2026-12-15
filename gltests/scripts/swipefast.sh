# swipefast.sh [N] [MS] [GAP_MS]: N fast home-screen swipes (alternating left/right, MS each, GAP_MS apart), like a user
# flicking pages. Reports SurfaceFlinger fps over the whole burst (page-flip counter, transaction 1013) and the
# launcher's HWUI frame times (gfxinfo; needs debug.hwui.profile=true when the launcher started).
B=/t4ram/busybox; N=${1:-12}; MS=${2:-150}; GAP=${3:-120}
fc() { service call SurfaceFlinger 1013 | $B sed -n 's/.*Parcel(\([0-9a-f]*\) .*/\1/p'; }
dumpsys power | $B grep -qE "Wakefulness=Awake" || { input keyevent 26; sleep 2; }
input keyevent 3; sleep 2
L=$(dumpsys activity activities | $B grep -m1 -oE "com\.android\.launcher[0-9]*"); dumpsys gfxinfo $L > /dev/null
a=$((0x$(fc))); t0=$($B date +%s%N)
i=0; while [ $i -lt $N ]; do
  if [ $((i % 2)) = 0 ]; then /t4ram/tdrag 560 480 80 480 $MS; else /t4ram/tdrag 80 480 560 480 $MS; fi
  $B usleep $((GAP * 1000)); i=$((i + 1))
done
b=$((0x$(fc))); t1=$($B date +%s%N); ms=$(( (t1 - t0) / 1000000 ))
echo "fast swipes: $N x ${MS}ms (gap ${GAP}ms): SF frames $((b - a)) in $ms ms = $(( (b - a) * 10000 / ms ))e-1 fps"
dumpsys gfxinfo $L > /t4ram/gfxl.txt
$B awk '/Draw\tProcess\tExecute/{f=1;next} f&&NF==3&&$1~/^[0-9.]+$/{n++; d+=$1; p+=$2; e+=$3; t=$1+$2+$3; if(t>m)m=t} f&&NF!=3&&n{f=0} END{if(n) printf "launcher HWUI frames=%d Draw %.1f Process %.1f Execute %.1f ms, worst frame %.0f ms\n", n, d/n, p/n, e/n, m}' /t4ram/gfxl.txt

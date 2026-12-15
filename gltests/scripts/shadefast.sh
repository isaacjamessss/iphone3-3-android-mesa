# shadefast.sh [N] [MS] [GAP_MS]: N very fast status-bar flicks (open/close alternating) + SF fps + SystemUI HWUI frames
B=/t4ram/busybox; N=${1:-20}; MS=${2:-80}; GAP=${3:-30}
fc() { service call SurfaceFlinger 1013 | $B sed -n 's/.*Parcel(\([0-9a-f]*\) .*/\1/p'; }
dumpsys power | $B grep -qE "Wakefulness=Awake" || { input keyevent 26; sleep 2; }
dumpsys gfxinfo com.android.systemui > /dev/null
a=$((0x$(fc))); t0=$($B date +%s%N)
i=0; while [ $i -lt $N ]; do
  if [ $((i % 2)) = 0 ]; then /t4ram/tdrag 320 4 320 820 $MS; else /t4ram/tdrag 320 820 320 4 $MS; fi
  $B usleep $((GAP * 1000)); i=$((i + 1))
done
b=$((0x$(fc))); t1=$($B date +%s%N); ms=$(( (t1 - t0) / 1000000 ))
echo "fast shade: $N x ${MS}ms (gap ${GAP}ms): SF frames $((b - a)) in $ms ms = $(( (b - a) * 10000 / ms ))e-1 fps"
dumpsys gfxinfo com.android.systemui > /t4ram/gfxs.txt
$B awk '/Draw\tProcess\tExecute/{f=1;next} f&&NF==3&&$1~/^[0-9.]+$/{n++; d+=$1; p+=$2; e+=$3; t=$1+$2+$3; if(t>m)m=t; if(t>50)s++} f&&NF!=3&&n{f=0} END{if(n) printf "systemui HWUI frames=%d Draw %.1f Process %.1f Execute %.1f ms, worst %.0f ms, frames >50 ms: %d\n", n, d/n, p/n, e/n, m, s}' /t4ram/gfxs.txt

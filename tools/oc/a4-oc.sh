# a4-oc.sh 800|1000|1200: live A4 CPU clock (2026-12-15; generalises a4-1ghz.sh). Stock voltage only.
# APLL = 48 MHz * M / (P=6 * 2^S=1): 800 M=200, 1000 M=250, 1200 M=300. Peripheral dividers fed by APLL are
# re-divided so they stay at the 800 MHz-era rates: PREDIV0 / BASE2 / CPU bus = APLL/(4|5|6) = 200 MHz,
# PREDIV3 = APLL/(5|6|7) = 160|167|171 MHz. Every change goes through stock 800 with the CPU parked on MPLL
# (500 MHz) while the APLL relocks; dividers are raised before and lowered after the PLL change.
P=/t4/peek
rd() { $P $1 | /t4/busybox awk '{print $3}'; }
wait40() { i=0; while [ $i -lt 200 ]; do v=$(rd 0xBF100040); [ $(( 0x$v & 0x40000000 )) = 0 ] && return 0; i=$((i+1)); done; echo "0x40 busy: $v"; }
waitlock() { i=0; while [ $i -lt 2000 ]; do v=$(rd 0xBF100000); [ $(( 0x$v & 0x20000000 )) != 0 ] && return 0; i=$((i+1)); done; echo "APLL no lock: $v"; return 1; }
case "$1" in
800)  M=200; D=4; D3=5 ;;
1000) M=250; D=5; D3=6 ;;
1200) M=300; D=6; D3=7 ;;
*) echo "usage: a4-oc.sh 800|1000|1200"; exit 2 ;;
esac
CON0=$(( 0x88000000 | (6 << 14) | (M << 3) | 1 ))
cur=$(rd 0xBF100000)
# park the CPU on MPLL with the (slower) target-or-larger dividers first, so nothing is ever over-clocked
BIG=$D; [ $(( (0x$cur >> 3) & 0x3ff )) -gt $M ] && BIG=$(( (0x$cur >> 3 & 0x3ff) * 4 / 200 ))
[ $BIG -lt $D ] && BIG=$D
$P 0xBF100044=$(printf 0x%x $(( 0x80000000 | BIG ))) 0xBF100050=$(printf 0x%x $(( 0x80000000 | BIG + 1 ))) 0xBF100078=$(printf 0x%x $(( 0x80000000 | BIG ))) >/dev/null
$P 0xBF100040=$(printf 0x%x $(( 0x80802001 | BIG << 8 ))) >/dev/null; wait40
$P 0xBF100040=$(printf 0x%x $(( 0x90802001 | BIG << 8 ))) >/dev/null; wait40
$P 0xBF100000=$(printf 0x%x $CON0) >/dev/null
if ! waitlock; then $P 0xBF100000=0x88018641 >/dev/null; waitlock; D=4; D3=5; echo "reverting to 800"; fi
$P 0xBF100040=$(printf 0x%x $(( 0x80802001 | D << 8 ))) >/dev/null; wait40
$P 0xBF100044=$(printf 0x%x $(( 0x80000000 | D ))) 0xBF100050=$(printf 0x%x $(( 0x80000000 | D3 ))) 0xBF100078=$(printf 0x%x $(( 0x80000000 | D ))) >/dev/null
$P 0xBF100000 0xBF100040 0xBF100044 0xBF100050 0xBF100078

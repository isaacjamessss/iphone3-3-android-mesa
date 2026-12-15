# a4-1ghz.sh [1000|800]: live A4 CPU clock change (2026-12-14). Peripheral clocks fed from APLL are re-divided
# so they end at their 800 MHz-era rates: PREDIV0 200, BASE2 200, CPU bus 200, PREDIV3 160->167 (1000/6).
# Order keeps every intermediate state at or below stock: dividers up, CPU parked on MPLL (500) while the
# APLL relocks, back to APLL. Needs /t4ram/peek (ADDR or ADDR=VAL). Revert = reboot or `a4-1ghz.sh 800`.
P=/t4/peek
rd() { $P $1 | /t4ram/busybox awk '{print $3}'; }
wait40() { i=0; while [ $i -lt 200 ]; do v=$(rd 0xBF100040); [ $(( 0x$v & 0x40000000 )) = 0 ] && return 0; i=$((i+1)); done; echo "0x40 busy: $v"; }
waitlock() { i=0; while [ $i -lt 2000 ]; do v=$(rd 0xBF100000); [ $(( 0x$v & 0x20000000 )) != 0 ] && return 0; i=$((i+1)); done; echo "APLL no lock: $v"; return 1; }
case "${1:-1000}" in
1000)
  [ "$(rd 0xBF100000)" = a0018641 ] || { echo "APLL not stock 800 ($(rd 0xBF100000)): refusing"; exit 1; }
  $P 0xBF100044=0x80000005 0xBF100050=0x80000006 0xBF100078=0x80000005 >/dev/null
  $P 0xBF100040=0x80802501 >/dev/null; wait40          # CPU bus /5 (160 for now)
  $P 0xBF100040=0x90802501 >/dev/null; wait40          # CPU on MPLL 500
  $P 0xBF100000=0x880187D1 >/dev/null; waitlock || { $P 0xBF100000=0x88018641 >/dev/null; waitlock; $P 0xBF100040=0x80802501 >/dev/null; echo reverted; exit 1; }
  $P 0xBF100040=0x80802501 >/dev/null; wait40          # CPU back on APLL = 1000
  ;;
800)
  $P 0xBF100040=0x90802501 >/dev/null; wait40
  $P 0xBF100000=0x88018641 >/dev/null; waitlock
  $P 0xBF100040=0x80802501 >/dev/null; wait40
  $P 0xBF100040=0x80802401 >/dev/null; wait40          # CPU bus /4
  $P 0xBF100044=0x80000004 0xBF100050=0x80000005 0xBF100078=0x80000004 >/dev/null
  ;;
esac
$P 0xBF100000 0xBF100040 0xBF100044 0xBF100050 0xBF100078

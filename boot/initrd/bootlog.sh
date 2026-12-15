#!/t4ram/busybox sh
# t4-bootlog: every 10 s save kernel log, logcat and Android process state to /data/bootlog
# (on the NAND, survives a forced reboot). Round count in /data/bootlog/round.
B=/t4ram/busybox; D=/data/bootlog; $B mkdir -p $D; n=0
$B mv $D/dmesg.txt $D/prev-dmesg.txt 2>/dev/null; $B mv $D/logcat.txt $D/prev-logcat.txt 2>/dev/null
while true; do
  n=$((n+1)); echo $n > $D/round
  $B dmesg > $D/dmesg.txt
  /system/bin/logcat -d -v time -b main -b system -b events > $D/logcat.txt 2>&1
  { $B date; $B uptime; $B cat /proc/meminfo | $B head -5; $B ps -o pid,stat,time,comm,args
    for p in $($B pidof app_process app_process32 system_server zygote 2>/dev/null); do
      echo "== pid $p $(cat /proc/$p/cmdline | $B tr '\0' ' ')"; $B grep -E "State|VmRSS|Threads" /proc/$p/status
      for t in /proc/$p/task/*; do echo "-- $t $(cat $t/comm) $($B grep State $t/status) wchan=$(cat $t/wchan)"; cat $t/stack 2>/dev/null | $B head -12; done
    done; } > $D/state.txt 2>&1
  $B sync; $B sleep 10
done

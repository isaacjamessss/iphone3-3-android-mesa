#!/t4ram/busybox sh
# t4-route: Android 5's netd rebuilds the ip rules without "lookup main": the USB link (adb, the NBD root) dies with them.
# Everything here must run from /t4ram (RAM): the root is not there while the rule is missing.
B=/t4ram/busybox
echo -1000 > /proc/self/oom_score_adj
n=0
while true; do
	$B ip rule | $B grep -q "^50:" || $B ip rule add prio 50 lookup main
	n=$((n+1)); if [ $n -lt 600 ]; then $B usleep 200000; else $B sleep 3; fi
done

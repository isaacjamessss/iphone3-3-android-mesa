#!/t4/busybox sh
# t4-clock: no RTC driver, every boot starts at 1970. First the last time we saw (saved on /data), then NTP once Wi-Fi is up.
B=/t4/busybox; F=/data/misc/t4-clock
ok() { [ "$($B date +%s)" -gt 1790000000 ]; }
s=$($B cat $F 2>/dev/null); [ "${s:-0}" -gt 1790000000 ] && ! ok && $B date -u -s "@$s" >/dev/null
synced=0; n=0
while true; do
	if [ $synced = 0 ]; then
		if $B ip addr show wlan0 2>/dev/null | $B grep -q "inet "; then
			h=$(/t4/t4-ntp time.google.com pool.ntp.org time.cloudflare.com 2>/dev/null) && { synced=1; echo "t4-clock: set from $h" > /dev/kmsg; }
		fi
		$B sleep 5
	else
		$B sleep 60; n=$((n+1)); [ $((n % 720)) = 0 ] && synced=0
	fi
	ok && { $B date +%s > $F.new; $B mv $F.new $F; }
done

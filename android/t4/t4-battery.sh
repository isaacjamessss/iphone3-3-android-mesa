#!/system/bin/sh
# t4-battery (2026-12-15): battery % + charging state for Android from the A4 PMU (READS only):
# voltage = PMU 0x8E:0x8D (mV, openiboot plat-a4 pmu.c), USB power = PMU 0x07 bit 0x08.
# Feeds the t4battery power_supply (module parameters); healthd/BatteryService pick it up.
B=/t4/busybox
M=/sys/module/t4battery/parameters
[ -d $M ] || insmod /t4/t4battery.ko
[ -d $M ] || exit 1
cap=-1
while true; do
	set -- $(/t4/pmutool r 0x8d 2 | $B awk '{print $3}')
	ps=$(/t4/pmutool r 0x07 1 | $B awk '{print $3}')
	if [ -n "$2" ] && [ -n "$ps" ]; then
		mv=$(( ($2 << 8) | $1 ))
		usb=$(( (ps & 0x08) != 0 ))
		if [ $mv -gt 2800 ] && [ $mv -lt 4500 ]; then
			ocv=$mv
			[ $usb = 1 ] && ocv=$((mv - 100))	# charge current lifts the terminal voltage
			t=$(echo $ocv | $B awk '{
				n = split("3300 3500 3680 3740 3770 3790 3820 3870 3930 4000 4100 4200", v, " ");
				split("0 3 10 20 30 40 50 60 70 80 90 100", p, " ");
				if ($1 <= v[1]) { print 0; exit } if ($1 >= v[n]) { print 100; exit }
				for (i = 2; i <= n; i++) if ($1 < v[i]) { printf "%d\n", p[i-1] + (p[i]-p[i-1]) * ($1 - v[i-1]) / (v[i] - v[i-1]); exit } }')
			if [ $cap -lt 0 ]; then cap=$t
			elif [ $usb = 1 ]; then [ $t -gt $cap ] && cap=$((cap + 1))
			else [ $t -lt $cap ] && cap=$((cap - 1)); fi
			[ $cap -gt 100 ] && cap=100
			if [ $usb = 1 ]; then
				if [ $cap -ge 100 ] || [ $mv -ge 4180 ]; then st=full; else st=charging; fi
				echo on > $M/usb_online
			else
				st=discharging
				echo off > $M/usb_online
			fi
			echo $mv > $M/battery_voltage
			echo $cap > $M/battery_capacity
			echo $st > $M/battery_status
		fi
	fi
	$B sleep 30
done

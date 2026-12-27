#!/t4/busybox sh
# iPhone 4 sound bring-up on mainline 7.3 + KitKat. Same recipe as the iDroid/ICS build that plays music
# (reference/ics-idroid-2026-12-14/root-icsflash/sbin/t4-audio-init.sh), paths moved to /t4/audio:
#   0. insmod snd-t4audio.ko (once), wait for /dev/t4audio
#   1. t4-beep (via /dev/mem): NCO0 = 1.4112 MHz, I2S0 gate, codec reset pulse, CS42L61 iOS 6.1.3 table
#      (verified + rewritten), I2S0 start TXCON 0x03000001 (one packed L<<16|R word per 44.1 kHz frame)
#   2. speaker: amp enabled WHILE silence streams (07=ce, 500 ms, 67=00, 200 ms) -> codec 0x6f = 0x84
# No PMU writes. Codec I2C0 shared with pmutool via flock /dev/.pmutool.lock.
# Usage: t4-audio-init.sh [spk|hp]   (default spk). Log: /dev/t4-audio-init.log
B=/t4/busybox; D=/t4/audio; T=$D/t4-beep
P="TXCON=03000001 MCLK=1411200 R0AV=10 IOSREGS=1 PROBE6F=1 INITONLY=1"
route=${1:-spk}
if [ ! -e /sys/module/snd_t4audio ]; then
    $B insmod $D/snd-t4audio.ko || echo "insmod snd-t4audio failed" >> /dev/t4-audio-init.log
fi
for i in $($B seq 40); do [ -c /dev/t4audio ] && break; $B usleep 100000; done
# 5.1: the default 0.73 s ring wakes the writer only at half, so AudioFlinger wants 0.37 s in one gulp and NuPlayer's 8192-frame
# track runs dry (> half of the song was silence). 4096 frames = 93 ms: no underruns (2026-12-23)
echo 4096 > /sys/module/snd_t4audio/parameters/max_queue
$B chmod 0666 /dev/t4audio  # ueventd.t4.rc is not read (ro.hardware=samsungs5l8930): mediaserver needs rw
if [ "$route" = spk ]; then
    $B env $P SPK=1 SPKDEFER=1 SPKMUTE=213 $T > /dev/t4-audio-init.log 2>&1
    $B dd if=/dev/zero bs=4096 count=48 of=/dev/t4audio 2>/dev/null &
    $B usleep 150000
    WREG=07=ce,d500,67=00,d200 RDREG=07,67,6f $T >> /dev/t4-audio-init.log 2>&1
    wait
else
    $B env $P SPKMUTE=212 $T > /dev/t4-audio-init.log 2>&1
fi
echo "$route" > /dev/t4-audio-route
$B chmod 644 /dev/t4-audio-route /dev/t4-audio-init.log

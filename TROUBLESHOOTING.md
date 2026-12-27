# Troubleshooting

## The phone is frozen / the screen stays black / I want iOS back

Hold **Power + Home** for about 10 seconds until the Apple logo appears. The phone starts iOS. This never
loses anything: Android, its apps and data stay on the phone, and iOS is not affected.

- **Screen stays dark more than ~4 minutes after "Boot Android":** press Home once. If nothing happens,
  Power + Home back to iOS and try again. If it keeps failing, run `./install.sh boot-files` again (phone
  in iOS) and check `/var/root/ip4/kl.log` on the phone (`ssh -p 2223 root@127.0.0.1` with `iproxy 2223 22`
  running).
- **Apple logo + "connect to iTunes" or a recovery screen after Boot:** the boot files did not load.
  Power + Home brings back iOS (nothing was written). Run `./install.sh boot-files` again.
- **First boot is slow:** the first start prepares every app (3-5 minutes on top of the ~2 minutes the
  screen is dark). Later boots are faster.

- **Android restarts into iOS by itself:** the kernel crashed; it restarts after 20 s instead of staying on and hot.
- **After updating this repo the UI is slow, or Wi-Fi/sound are missing:** kernel and Android must come from the same version.
  Run `image` (or `image51`), `flash-image` **and** `boot-files` again (erases Android's apps and data).
- **Android 5.1, first start:** dark for up to 10 minutes, and the interface restarts once to set the screen size. If it stays
  tiny or huge: `adb shell rm /data/local/.t4-firstboot`, then restart Android.
- **Every app closes at once on a changed 4.4/5.1 image:** `framework-res.apk` and the `EMULATED_STORAGE` lines of the init
  file must match; build the image again.

## Getting a shell / adb

The phone appears on the PC as a USB network card (when Android runs and the cable is plugged in) and as a
USB serial port.

**adb over the USB network** (phone = `192.168.7.2`, port 5555):
```
ip link                                     # find the new interface, e.g. usb0 or enp0s20u1
sudo ip addr add 192.168.7.1/24 dev usb0    # use that name
sudo ip link set usb0 up
adb connect 192.168.7.2:5555
adb shell                                   # root shell
```

**Serial root shell** (works even when the Android UI does not): `picocom /dev/ttyACM0` (or
`screen /dev/ttyACM0`). Commands: put `/t4ram/busybox` in front of busybox tools, e.g.
`/t4ram/busybox ps`.

## Logs

| What | How |
|---|---|
| kernel log | `adb shell dmesg` |
| Android log | `adb logcat` |
| boot log saved to the flash every 10 s (survives a forced restart) | `adb shell start t4-bootlog`, then after the next boot `adb pull /data/bootlog` |
| Wi-Fi driver bring-up | `adb shell cat /t4/wifi/wifi-try.log` and `dmesg | grep -i -E "brcm|t4-wifi|sdhci"` |
| NAND driver statistics | `adb shell cat /sys/module/t4nand/parameters/stats` |
| GPU | `adb shell dmesg | grep -i sgx`, `adb logcat -s t4sgx` |

## Turning things off

**The 1 GHz overclock** (if the phone crashes under load or gets hot):
```
adb shell rm /t4/oc-1000      # takes effect at the next boot (stock 800 MHz)
adb shell touch /t4/oc-1000   # back on
```
Live, without a reboot: `adb shell /t4/busybox sh /t4/a4-1ghz.sh 800`.

**NAND speed-ups** (`/init.t4.rc`, on 5.1 `/init.samsungs5l8930.rc`; section `on early-init`, all on by default and verified on the phone:
md5 round-trips, 75805 pages with hardware AES, 0 mismatches). Each one can be switched live:
```
adb shell 'echo 0 > /sys/module/t4nand/parameters/write_async'    # pipelined writes on both flash buses
adb shell 'echo 0 > /sys/module/t4nand/parameters/write_dma_irq'  # interrupt-driven write DMA
adb shell 'echo 0 > /sys/module/t4nand/parameters/lazy_rmw'       # skip needless read-modify-write
adb shell 'echo 0 > /sys/module/t4nand/parameters/hw_aes'         # hardware AES for reads (0 = software AES)
adb shell 'echo 0 > /sys/module/t4nand/parameters/read_wait'      # reads: 2 = sleep + DMA IRQ (default), 0 = busy loop
```
To make a change permanent, edit the `write /sys/module/t4nand/parameters/...` lines in `/init.t4.rc`
(`adb pull /init.t4.rc`, edit, `adb push init.t4.rc /init.t4.rc`). Details: docs/NAND-DMA-2026-12-14.md.

**GPU driver shortcuts** (if something renders wrong): `adb shell setprop debug.mesa.sgx.perf.opaque 0`
(then `mul8`, `stcache`, `fscache`, `vsec`), then `adb shell 'stop; start'`. Queued screen flips:
`adb shell setprop debug.t4.asyncflip 0`, same restart. Details: docs/PERF-2026-12-23.md, docs/PERF-MESA-2026-12-14.md.

## Wi-Fi does not come up

Start with `./install.sh wifi` (Android running, cable plugged in): it checks everything and says what
to do. Full guide: [WIFI.md](WIFI.md).

- `./install.sh flash-image` warns if the phone's iOS has a different Wi-Fi firmware than the tested
  4.221.90.5. Wi-Fi may not work then; everything else does.
- Without a MAC address the chip never starts its radio. The installer writes your phone's own MAC
  (or the placeholder `02:1a:11:00:00:01` with `REAL_MAC=0`) into `/system/etc/firmware/nvram.txt`.
- Look at `/t4/wifi/wifi-try.log`: the loader retries a few driver variants by itself.
  `wifi/README.md` and `wifi/DEBUG-UPLOAD.md` explain every message.

## Touch is offset or does not react

The touch driver needs this phone's factory calibration, which `./install.sh boot-files` reads from iOS.
Run that step again with the phone in iOS (unlocked). Touch starts a few seconds after the screen wakes.

**Audio DMA** (if sound stutters or is silent after an update): the old CPU-fed driver is still in the module.
Edit `/t4/audio/t4-audio-init.sh`: `insmod $D/snd-t4audio.ko` -> `insmod $D/snd-t4audio.ko dma=0`, reboot.
`adb shell cat /dev/t4audio` shows the engine (`engine cdma`), underruns and DMA stalls.

**zram** (192 MB compressed swap, lz4): `adb shell rm /t4/zram-on` (next boot). Needed for ART (below).

**GPU completion poll** (2 ms; was 250 us, which cost ~20% CPU in games):
`adb shell 'echo 250 > /sys/module/powervr_sgx/parameters/poll_us'` (live); permanent in `/init.t4.rc`.

**UI defaults** (touch/lock/dial-pad sounds off, 0.5x animations): set once after the first boot by
`/t4/t4-settings.sh`; change them in Settings. Each UI sound keeps the audio stream open for ~5 s.

## Faster apps on 4.4: ART (optional, KitKat's experimental runtime; 5.1 always uses ART)

Ahead-of-time compiled apps. On the test phone it gave status bar pull 14 -> 19 fps and home screen 32 -> 35 fps (2026-12-15,
measured before the L2 cache was on). Installing a big app can take minutes.
The first boot after switching compiles everything (~10-15 minutes, black/looping boot animation: leave it
on USB power). Needs zram (on by default).
```
adb shell 'setprop persist.sys.dalvik.vm.lib libart.so; stop; start'    # on (restarts Android)
adb shell 'setprop persist.sys.dalvik.vm.lib libdvm.so; stop; start'    # back to Dalvik
```

## Sound

Android 5.1 switches between speaker and headphones by itself. On 4.4 use the **Audio Output** app (no headphone detection).
Volume keys work in every app. If there is
no sound at all: `adb shell dmesg | grep -i t4audio` and `adb shell getprop init.svc.t4-audio`.

## Removing it

- Boot option: delete `/Applications/Ip4Boot.app`, `/usr/bin/ip4boot`, `/var/root/ip4`, `/var/root/mt`,
  `/linuxkernel`, `/linuxrd`, `/kernelcache`, `/ramdisk`, `/devicetree`, `/applelogo` in iOS, then run
  `su mobile -c uicache`.
- The partitions stay (iOS does not mind). Giving the space back to iOS needs the backed-up partition table
  from step 2 (`work/iphone-4-android/nand-build/install/backup-ios/`) or an iTunes restore.

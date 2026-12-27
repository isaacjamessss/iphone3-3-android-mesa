# Android 5.1.1 (Lollipop) on the iPhone 4

`./install.sh image51` (or `all51`) builds it from Google's own 5.1.1 SDK image (armeabi-v7a r02, LMY48X) on your PC. Same
phone partitions, same kernel, same boot files and same GPU driver as 4.4; the boot ramdisk reads the file `OS` on the "Linux"
partition (`lp51` or `kk44gpu`) and starts that folder. One Android at a time: flashing the other one erases the first.

## State (test phone, 2026-12-23)

| | |
|---|---|
| Works | starts from the NAND, GPU UI, touch, buttons (Home twice = recent apps), Wi-Fi, speaker and headphones **with automatic switching**, brightness, app installs, zram, MTP storage, clock from the internet |
| Speed | home screen swipes 58-59 fps, status bar pull 41-50, Settings scrolling 53-59 (at 320x480) |
| Seen working, not confirmed | Bluetooth switches on and finds devices; **pairing and music have not been confirmed on 5.1** (they work on 4.4) |
| Limited | battery %: the voltage register holds the value from the start of the phone, so the number does not move until you restart |
| Not there | what 4.4 lacks too: calls, SMS, mobile data, camera, microphone |

**What has not been tested:** an image made by *this installer* has not been booted yet. It was compared file by file with the
recipe of the system on the test phone, but that one was partly updated while running. Two things are new in the installer:
Google's own Launcher2 / Calculator / Clock / Music instead of the test phone's apps, and the first-start step below.

## The first start

The first start of a fresh image has not been timed; some apps are compiled during it. Leave it on USB power and give it up to 10
minutes with a dark screen (the boot animation is off). Later starts took about a minute after the kernel was up. Shortly after
the home screen or lock screen appears, the interface restarts **once** by itself: `/t4/t4-firstboot.sh` has switched it to
320x480 / density 160. That is a quarter of the pixels, scaled up by the GPU. Full resolution, slower:
```
adb shell "wm size reset; wm density reset"      # then restart Android
```

## What is added to Google's image

| Piece | Why |
|---|---|
| `lollipop/root/init.samsungs5l8930.rc`, `fstab`, `ueventd`, `default.prop.add` | services, modules, emulated storage, small Dalvik heap, HWUI cache sizes |
| `init.rc` (two edits in `scripts/stage-tree51.sh`) | `/` stays writable; `lmkd` is not critical (this kernel has no memory cgroup) |
| `lib/egl/*_t4sgx.so`, `libgallium`, `libEGL_sgxmesa`, `libdrm`, gralloc | the GPU driver. Mesa is the same file as on 4.4; the EGL wrapper and gralloc are built for 5.1 (`lollipop/build.sh`) |
| `bin/app_process` -> `libt4wpa.so` (`lollipop/src/wpactl.c`) | the SDK image's `wpa_ctrl_*` functions are empty stubs, so Wi-Fi never got past "Turning on"; this preloads real ones. It also turns Android 5's connected-scan command into a plain scan, so saved networks reconnect, and lets the lock screen show a wallpaper on this "low RAM" device |
| `bin/dex2oat` -> `dex2oat.real` | adds `-Xnorelocate`; without it every app install fails (`INSTALL_FAILED_DEXOPT`) |
| `bin/iptables`, `ip6tables` | do nothing, successfully: the lean kernel has no netfilter, and netd gives up on the network when they fail |
| `/t4/t4-route.sh` | netd 5.x drops the "main" routing table from the rules; this keeps the USB network reachable |
| `/t4/t4-jack` (`android-src/jack`) | headphone detection: the CD3282 chip on I2C, set up as iOS does it |
| `/t4/t4-clock.sh`, `t4-ntp` | the clock: last saved time at the start, then NTP when Wi-Fi is up |
| `/t4/t4-usb.sh` | MTP + USB network (adb) |
| Bluetooth | the 5.1.1 stack of Google's Nexus 7 2012 (LMY47V): same Broadcom chip family, and built for a CPU without `sdiv` like ours |
| `framework-res.apk`, `Settings.apk` | changed on your PC by `image/apkedit.py` (same-size edits, signed with AOSP's public test key): emulated storage, black Settings. `LIGHT=1 ./install.sh image51` keeps the white Settings |
| removed | `lollipop/system-remove.txt`; keep some with `KEEP_APPS="Browser Email" ./install.sh image51` |

There is no app store. Install APKs with `adb install app.apk` (`./install.sh adb` first), or copy them over MTP and use a file
manager. A different home screen or music player installs the same way.

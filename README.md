# Android 4.4 KitKat on the iPhone 4 (CDMA), with an open-source GPU driver

Android 4.4.2 KitKat running on an **iPhone 4 CDMA (iPhone3,3, "n92ap")**, installed on the phone's own
storage next to iOS 6.1.3, on a **mainline Linux 7.3.6** kernel, with **GPU-accelerated graphics through a
fully open-source driver stack** for the PowerVR SGX535 (Mesa's `sgx` gallium driver + the `powervr_sgx`
DRM kernel driver + an open GPU microkernel). No Apple or Imagination GPU blobs.

> **⚠️ Work in progress.** The UI is rendered by the GPU, but **poorly**: it works, yet it is slow and
> choppy. **Games are WIP and mostly don't boot yet.** The CPU is **overclocked to 1 GHz** by default (see
> below). Treat this as a tech demo, not a daily phone.
>
> **The newest GPU speed-up build has not been run on the phone yet.** The Mesa library shipped here has the
> 2026-12-14 CPU-saving changes and the EGL library has a new MSAA fix; both are built but untested on
> hardware. If the UI renders wrong, see [TROUBLESHOOTING.md](TROUBLESHOOTING.md) ("Mesa CPU-saving caches").
>
> **New to this? Start with [BEGINNERS.md](BEGINNERS.md)**: a step-by-step guide. Nothing needs to be
> compiled or downloaded by hand; the scripts fetch every missing piece.

You start it from iOS with one tap (the **Ip4Boot** app). No computer is needed after the install, and iOS
keeps working.

> Successor of [iphone-4-android](https://github.com/isaacjamessss/iphone-4-android) (Android 4.0 / 2.3 on
> the old iDroid 3.0 kernel, software rendering). This repo uses the same phone partitions.

## What works

| Works | Notes |
|---|---|
| Android 4.4.2 KitKat from the NAND | system, apps and data on the phone's flash; everything you install stays |
| GPU-rendered UI | open-source Mesa SGX535 driver, zero-copy compositing (SurfaceFlinger renders straight into the scanout buffer). Home screen swipes ~32-35 fps, status bar pull ~19 fps (2026-12-15, [docs/PERF-2026-12-15.md](docs/PERF-2026-12-15.md)) |
| Wi-Fi | brcmfmac (BCM4329) + AOSP wpa_supplicant_8: Settings > Wi-Fi, WPA/WPA2. Guide + check script: [WIFI.md](WIFI.md) |
| Bluetooth | scan, pair, **A2DP headphones/speakers**, on/off (BCM4329 on uart3, Android's bluedroid stack). Guide: [BLUETOOTH.md](BLUETOOTH.md) |
| Speaker + headphone audio | music, videos, ringtones. Played by **DMA** (CDMA channel 0x1a) since 2026-12-15: clean, and nearly no CPU. Pick the output with the **Audio Output** app |
| Boot animation | KitKat's (or yours: `/data/local/bootanimation.zip`, 320x480 frames) |
| Battery % | estimated from the battery voltage (PMU), charging shown on USB |
| Games | Flappy Bird plays at ~33-39 fps (the game runs at ~0.6x speed: its logic is tied to 60 fps) |
| Touch screen | with your phone's own factory calibration |
| Buttons | Home, Power (screen off/on, hold = power menu), Volume up/down; the **ring/silent switch = Back** |
| Screen off + brightness | brightness slider and auto screen-off |
| Shared storage | one `/sdcard` for all apps |
| 1 GHz CPU (**overclock, on by default**) | the A4 overclocked from 800 MHz (iPad 1 clock, stock voltage); stable on the test phone; switch it off with `adb shell rm /t4/oc-1000` if yours crashes or gets hot |
| Boots from iOS | Ip4Boot app, no PC needed after the install |
| Persistent apps and data | everything is on the flash |
| Flash speed | ~5.6 MB/s writes, ~4 MB/s reads |

| Does not work (yet) | |
|---|---|
| Cellular (calls, SMS, data) | no baseband support |
| Camera, microphone | no drivers |
| Headphone jack detection | plugging headphones in does not switch by itself: open the **Audio Output** app and tap Headphones / Speaker |
| Most 3D games (WIP) | many 3D/GL games still don't start (black screen or close) |
| 1.2 GHz | not stable at stock voltage |

## What you need

- **iPhone 4 CDMA (iPhone3,3, model A1349)**, tested on the 8 GB model. The GSM iPhone 4 (iPhone3,1/3,2)
  is NOT supported. The installer checks the model and refuses anything else.
- **iOS 6.1.3, jailbroken** (e.g. p0sixspwn), with **OpenSSH** and **Link Identity Editor (ldid)** from Cydia.
  You need the iOS root password (Cydia's default is `alpine`; change it with `passwd`).
- About **4 GB free in iOS** (Settings > General > Usage) if the phone was never partitioned for Android.
- A **Linux PC** with a USB cable and ~6 GB free disk space. `./install.sh setup-pc` installs the packages for you; by hand (Debian/Ubuntu names):
  ```
  sudo apt install python3 python3-cryptography usbmuxd curl unzip fakeroot e2fsprogs cpio gzip patch \
                   clang llvm openssh-client libimobiledevice-utils libusbmuxd-tools git adb
  ```
  (Arch: `python python-cryptography curl unzip fakeroot e2fsprogs cpio gzip patch clang llvm openssh
  libimobiledevice libusbmuxd git android-tools`.)
- An iTunes/Finder backup of the phone, just in case.

## Install (about 30 minutes, mostly waiting)

**Short version:** `./install.sh setup-pc` (installs the PC packages), then `./install.sh all` (runs every
step below in order). Full walkthrough for beginners: [BEGINNERS.md](BEGINNERS.md).

Each step is one command. Each step checks what it needs first, tells you what to do next, and asks before
it writes anything to the phone. If a step fails, fix what it says and run the same step again.

```
git clone https://github.com/isaacjamessss/iphone3-3-android-mesa.git
cd iphone3-3-android-mesa
```

**1. Check the PC (and the phone, if plugged in):**
```
./install.sh check
```

**2. Partitions (once per phone; phone in iOS, unlocked, on USB):**
```
./install.sh partitions
```
If your phone already has the Android partitions (because you installed the earlier project's NAND build),
this just says so. If not, it runs the earlier project's partitioning tool for you: iOS shrinks its own
Data partition (nothing is deleted), then you put the phone in **DFU mode** when asked (hold Power + Home
10 s, release Power, keep holding Home 10 s: the screen stays black) and a small Linux writes the new
partition table. The phone then restarts into iOS.

**3. Build Android (PC only, ~3 minutes, downloads ~230 MB from Google):**
```
./install.sh image
```
Downloads Google's official Android 4.4.2 SDK system image and the AOSP ringtones, and adds this port's
files (drivers, GPU libraries, settings).

**4. Put Android on the phone (phone in iOS, on USB, ~5 minutes):**
```
./install.sh flash-image
```
Copies the Wi-Fi firmware and the Bluetooth patch from the phone's own iOS, builds the Android partition and lets iOS write it.

**5. Install the boot files and the app (phone in iOS, on USB, ~2 minutes):**
```
./install.sh boot-files
```
Downloads 4 small files of Apple's iOS 6.1.3 firmware for your phone from Apple, patches the bootloader,
reads your phone's touch calibration, and installs everything plus the **Ip4Boot** app (shown as
"Android" on the home screen).

**6. Boot Android:**
```
./install.sh first-boot      # prints these instructions
```
On the phone: open **Android** (Ip4Boot) > **Boot Android** > **Boot**. iOS closes and the screen goes
**dark**. Wait: it wakes up by itself after about 2 minutes (pressing Home once a few seconds after it went
dark wakes it sooner). The first boot then takes a few more minutes. You can unplug the cable.

**Back to iOS:** hold **Power + Home** for ~10 s until the Apple logo. Android stays installed; boot it
again from the app whenever you like.

Problems? See [TROUBLESHOOTING.md](TROUBLESHOOTING.md). Want to change or rebuild something? See
[DEVELOPERS.md](DEVELOPERS.md).

## What gets changed on the phone

- Two partitions next to iOS ("LinuxSystem" and "Linux", made by step 2). Android lives entirely in
  "Linux"; iOS's own partitions are smaller but untouched otherwise.
- In iOS: `/linuxkernel`, `/linuxrd`, `/kernelcache`, `/ramdisk` (hard links), `/devicetree`, `/applelogo`
  (~11 MB on the System partition), `/var/root/ip4/`, `/var/root/mt/`, `/usr/bin/ip4boot` and
  `/Applications/Ip4Boot.app`. Delete them to remove the boot option. Nothing of iOS is replaced and
  iOS's boot is not modified: the phone always powers up into iOS.

## How it works (short)

Ip4Boot runs `kloader`, which starts a patched copy of Apple's iBEC bootloader from iOS. iBEC loads a small
boot stub, the Linux 7.3.6 kernel and a 1.5 MB boot ramdisk from iOS's System partition. The ramdisk loads
the NAND driver (`t4nand`: Apple's VSVFL/YAFTL flash layers, read/write, hardware AES), mounts the "Linux"
partition (ext4), loads the GPU driver and switches to Android. Details: [DEVELOPERS.md](DEVELOPERS.md).

## Credits

- **iDroid project** and **openiBoot**: the original iPhone/iPod Linux ports, and the reference for
  the NAND, audio, Wi-Fi and touch hardware.
- **Peterdobby / touch4-idroid**: the iPod touch 4 Android port this work started from (its touch driver is used here).
- **[The1TrueJoe / powervr_sgx](https://github.com/The1TrueJoe/powervr_sgx)**: the open-source PowerVR SGX
  driver stack (DRM kernel driver, Mesa gallium driver and shader compiler, open GPU microkernel) this port's
  GPU support is built on. Without it there would be no GPU acceleration here.
- **[archeYR (Adam Słaboń) / linux, branch `apple-n90`](https://github.com/archeYR/linux/tree/apple-n90)**: the
  mainline Linux port to the Apple A4 / S5L8930 (iPhone 4 GSM, n90) this kernel is forward-ported from
  (commit `8e79d535`, 6.17-rc1), building on Joey Hewitt's and the iDroid project's earlier S5L8930 work.
  archeYR's [openiBoot](https://github.com/archeYR/openiBoot) fork was also used during bring-up.
- **Mesa**, **the Linux kernel**, **AOSP** (Android, wpa_supplicant_8 / hostap, system sounds),
  **BusyBox**, **Alpine Linux / musl**, **Legacy iOS Kit** (kloader), **p0sixspwn** (jailbreak).

Licenses: see [LICENSE](LICENSE) (GPL-2.0 for kernel and our code, MIT for the Mesa / GPU parts,
Apache-2.0 for Android pieces). No Apple files are in this repository: the installer downloads them from
Apple or copies them from your own phone. The only Google-built files are the Bluetooth stack from the
Nexus 7 KitKat factory image (AOSP code, Apache-2.0; see LICENSE); everything else of Google's is downloaded.

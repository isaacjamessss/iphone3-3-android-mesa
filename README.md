# Android 4.4 KitKat and 5.1 Lollipop on the iPhone 4 (CDMA), with an open-source GPU driver

Android **4.4.2** or **5.1.1** running on an **iPhone 4 CDMA (iPhone3,3, "n92ap")**, installed on the phone's own
storage next to iOS 6.1.3, on a **mainline Linux 7.3.6** kernel, with **GPU-accelerated graphics through a
fully open-source driver stack** for the PowerVR SGX535 (Mesa's `sgx` gallium driver + the `powervr_sgx`
DRM kernel driver + an open GPU microkernel). No Apple or Imagination GPU blobs.

> **New (2026-12-23): it is fast now.** The A4's L2 cache had been off all along. With it on, a much smaller
> kernel and a faster GPU driver, Flappy Bird runs at a constant **60 fps** (was 35) and heavier 2D games at ~42 (was 22-28).
> What was wrong and how it was measured: [docs/PERF-2026-12-23.md](docs/PERF-2026-12-23.md).
> **And Android 5.1**: `./install.sh all51`, see [docs/ANDROID51.md](docs/ANDROID51.md).
>
> **⚠️ Still a hobby project.** No calls, SMS, mobile data, camera or microphone, and most 3D games do not start. The CPU is
> **overclocked to 1 GHz** by default, and the kernel leaves out the Spectre mitigations and the firewall to save time (see below).
>
> **How far this is tested.** Android 4.4 with this kernel and GPU driver ran on the test phone on 2026-12-23, and 5.1 runs from
> the same phone's flash. The *packaging* here is newer: an image freshly built by this installer has been checked file by
> file on the PC but not booted yet, and the boot ramdisk has the latest Wi-Fi fix built in for the first time. If something does not
> start, Power + Home brings back iOS; please open an issue with the boot log ([TROUBLESHOOTING.md](TROUBLESHOOTING.md)).
>
> **New to this? Start with [BEGINNERS.md](BEGINNERS.md)**: a step-by-step guide. Nothing needs to be
> compiled or downloaded by hand; the scripts fetch every missing piece.

You start it from iOS with one tap (the **Ip4Boot** app). No computer is needed after the install, and iOS
keeps working.

> Successor of [iphone-4-android](https://github.com/isaacjamessss/iphone-4-android) (Android 4.0 / 2.3 on
> the old iDroid 3.0 kernel, software rendering). This repo uses the same phone partitions.

## What works

| Works | 4.4.2 | 5.1.1 |
|---|---|---|
| Runs from the phone's flash | yes; apps and data stay | yes |
| GPU-rendered UI | yes, zero-copy (SurfaceFlinger renders straight into the screen's buffer) | yes; home screen swipes ~58 fps, status bar pull 41-50 fps |
| 2D games | Flappy Bird 60 fps, Block Puzzle ~42 fps | same driver, not measured |
| Wi-Fi (WPA/WPA2, 2.4 GHz) | yes, guide + check script: [WIFI.md](WIFI.md) | yes |
| Bluetooth | scan, pair, **A2DP headphones/speakers**: [BLUETOOTH.md](BLUETOOTH.md) | switches on and finds devices; pairing and music **not confirmed** |
| Speaker + headphones | yes, played by DMA. Choose the output in the **Audio Output** app | yes, switches **by itself** when you plug headphones in |
| Battery % | estimated from the voltage at the start of the phone: does not move until a restart | same |
| Touch screen | with your phone's own factory calibration | same |
| Buttons | Home, Power (hold = menu), Volume; **ring/silent switch = Back** | same + Home twice = recent apps |
| Screen off, brightness | yes | yes |
| Storage | one `/sdcard` for all apps, files over USB (MTP) | same |
| 1 GHz CPU (**overclock, on by default**) | from 800 MHz, stock voltage (the iPad 1's clock); stable on the test phone; off: `adb shell rm /t4/oc-1000` | same |
| Boots from iOS | Ip4Boot app, no PC needed after the install | same |

| Does not work (yet) | |
|---|---|
| Cellular (calls, SMS, data) | no baseband support |
| Camera, microphone | no drivers |
| Headphone detection on 4.4 | open the **Audio Output** app and tap Headphones / Speaker (5.1 does it by itself) |
| Most 3D games | many don't start (black screen or close) |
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

**Short version:** `./install.sh setup-pc` (installs the PC packages), then `./install.sh all` for Android 4.4 or
`./install.sh all51` for Android 5.1 (runs every step below in order). Full walkthrough for beginners: [BEGINNERS.md](BEGINNERS.md).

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
./install.sh image        # Android 4.4.2
./install.sh image51      # or Android 5.1.1
```
Downloads Google's official Android SDK system image (4.4: also the AOSP ringtones) and adds this port's
files (drivers, GPU libraries, settings). The one you built last is the one the next step installs.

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

**Switching between 4.4 and 5.1, or updating from an earlier version of this repo:** run steps 3, 4 and 5 again. Step 4
erases Android's apps and data. Always do 4 **and** 5 after updating the repo: kernel, drivers and Android belong together.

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
  (~6 MB on the System partition), `/var/root/ip4/`, `/var/root/mt/`, `/usr/bin/ip4boot` and
  `/Applications/Ip4Boot.app`. Delete them to remove the boot option. Nothing of iOS is replaced and
  iOS's boot is not modified: the phone always powers up into iOS.

## How it works (short)

Ip4Boot runs `kloader`, which starts a patched copy of Apple's iBEC bootloader from iOS. iBEC loads a small
boot stub, the Linux 7.3.6 kernel and a 1.6 MB boot ramdisk from iOS's System partition. The ramdisk loads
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
Apple or copies them from your own phone. The only Google-built files are the Bluetooth stacks from the
Nexus 7 factory images (KitKat and 5.1; AOSP code, Apache-2.0; see LICENSE); everything else of Google's is downloaded.

# Developer notes

How the port is put together, and how to rebuild or change each piece. Users only need README.md.

## Boot chain

```
iOS 6.1.3 ── Ip4Boot.app ── slate-helper (setuid) ── /usr/bin/ip4boot ── kloader
   └─ patched iBEC (/var/root/ip4/iBEC.linux): mounts iOS System, loads /linuxkernel, /linuxrd,
      /devicetree, /applelogo; no signature checks, never writes NVRAM, powers the panel
        └─ /linuxkernel = Apple "kernelcache" container: relocator (boot/payload/relocator.S)
           + boot stub (ATAGs: 496 MB RAM, initrd 0x08000000 + size, cmdline)
           + zImage-dtb (Linux 7.3.6 + s5l8930-apple-n90.dtb) entered at 0x02000000
             └─ /linuxrd = boot/initrd (busybox + musl), its /init:
                  PC serving a system over USB (NBD, below)? then /dev/t4data = that
                  insmod t4nand (Apple VSVFL + YAFTL + LwVM, hardware AES, DMA) -> /dev/t4data
                  mount /dev/t4data (ext4, LwVM partition "Linux") on /t4
                  OS=$(cat /t4/OS) = kk44gpu (4.4) or lp51 (5.1); below: kk44gpu
                  / (new root) = bind /t4/kk44gpu/root      (KitKat ramdisk + our init files + /t4 overlay)
                  /system      = bind /t4/kk44gpu/system    (plain directory: no squashfs page-fault stalls)
                  /data        = bind /t4/kk44gpu/data
                  /t4/kk44gpu/GPU exists -> insmod gpu-sched drm_exec drm_gpuvm powervr_sgx (once per boot!)
                  touch: PMU LDO on, t4-touch-input (userspace driver -> uinput)
                  usb0 = 192.168.7.2
                  /lean/**/*.ko = the modules Android loads later: copied to /t4/lean, bound over /t4/**/*.ko
                  switch_root -> Android /init
```

Android 5.1 has its own init file and pieces: [docs/ANDROID51.md](docs/ANDROID51.md). The rest of this section is 4.4.

Android's `/init.rc` is Google's with two changes (`android/root/init.rc.patch`): it imports
`/init.t4.rc` instead of `init.${ro.hardware}.rc`, and `/` stays writable. `android/root/init.t4.rc` does
the rest: NAND speed-up switches, FUSE for the shared `/sdcard`, and bind mounts of the `/t4` overlay over
`/system`:

| bind mount | from |
|---|---|
| `/system/lib/egl/libEGL_t4sgx.so` | `/t4/libEGL_t4sgx.so` (EGL wrapper) |
| `/system/lib/libEGL_sgxmesa.so`, `/system/lib/libgallium-26.2.5.so` | `/t4/...` (Mesa) |
| `/system/lib/hw` | `/t4/hw` (Google's generic HALs + gralloc, audio, lights) |
| `/system/media/audio` | `/t4/media-audio` (AOSP sounds) |
| `/system/bin/wpa_supplicant` | `/t4/wifi/wpa_supplicant` |
| `/system/etc/audio_policy.conf` | `/t4/audio_policy.conf` |

So you can replace any of these on a running phone by copying a file into `/t4` (`/` is writable) and
restarting the framework (`stop; start`), without rebuilding the image. Services started by init.t4.rc:
t4-buttons (GPIO -> uinput), t4-flip (zero-copy scanout module + CMA heap node), t4-audio(-ctl),
t4-sdcard, t4-oc (1 GHz if `/t4/oc-1000` exists), t4-backlight (lights HAL FIFO -> PMU), t4-wifi
(sdhci-t4 + brcmfmac), wpa_supplicant, dhcpcd, adb over TCP, a root shell on the USB serial port.

## Graphics stack

```
SurfaceFlinger / HWUI / apps (GLES 1.1 + 2.0)
  └─ libEGL_t4sgx.so + libGLES*_t4sgx.so   android-src/egl-wrapper: Android EGL driver ("t4sgx")
       - window surfaces = Mesa pbuffers; eglSwapBuffers hands the frame to gralloc
       - zero-copy: gralloc's framebuffer buffers are CMA dma-bufs that Mesa renders into directly
         (eglT4PbufferDmabuf) and that t4flip scans out
       - EGLImage (EGL_NATIVE_BUFFER_ANDROID) for app buffers / SurfaceTexture
  └─ libEGL_sgxmesa.so + libgallium-26.2.5.so   Mesa 26.2.5 + mesa/mesa-26.2.5-sgx.patch
       - gallium driver src/gallium/drivers/sgx, winsys src/gallium/winsys/sgx, compiler src/sgx
       - surfaceless EGL platform, render node /dev/dri/renderD128
  └─ powervr_sgx.ko (kernel/drivers/powervr_sgx): DRM driver, MMU, job submission, open microkernel
       (boot/initrd/lib/firmware/powervr_sgx/sgx535_ukernel.bin, built from The1TrueJoe/powervr_sgx ukernel/)
gralloc.samsungs5l8930.so (android-src/gralloc) + t4flip-async.ko (kernel/out-of-tree/t4flip): scanout; flips queued on
the buffer's write fence
```

Performance notes: docs/PERF-2026-12-23.md (L2 cache, lean kernel, opaque passes, mul8, Thumb build, queued flips),
docs/PERF-MESA-2026-12-14.md (per-draw CPU cost, `debug.mesa.sgx.perf.*` switches).

## Repository map

| Path | What |
|---|---|
| `install.sh`, `scripts/` | the installer (each step is one script; `lib.sh` = shared ssh/phone helpers) |
| `lollipop/` | everything only Android 5.1 needs: init files (`root/`), files for `/system`, `/t4` programs, sources (`src/`), `build.sh`, `system-remove.txt` |
| `image/` | NAND image helpers: `apkedit.py` (changes and signs Google's APKs on your PC) + `aosp-testkey/`, `system-remove.txt` (what is removed from Google's /system), `sounds-list.txt`, `fixmodes.py`, `mksparse.py` |
| `android/root/` | Android `/` files: `init.t4.rc`, `default.prop`, `fstab.t4`, `ueventd.t4.rc`, `init.rc.patch` |
| `android/t4/` | the `/t4` overlay as it runs on the phone (binaries + scripts) |
| `android/system/` | small files added to `/system` (input config, feature XMLs, egl.cfg) |
| `android/gpu/` | prebuilt GPU libraries (`/system/lib` layout) |
| `boot/` | kernel (`zImage-dtb`), boot stub, boot ramdisk tree (`initrd/`; `lean/` = the modules for Android), payload builder (`payload/`) |
| `ios/` | Ip4Boot.app (+ source), `ip4boot`, `kloader`, iOS helper tools (`t4-sparseput`, `devsize`, `t4-hfs`) |
| `kernel/` | `linux-7.3.6-iphone4.patch` (everything vs kernel.org 7.3.6), `config` (complete), `lean.config` (the short list behind it), readable copies of our drivers, older diffs, `build-kernel.sh` |
| `mesa/` | `mesa-26.2.5-sgx.patch` (everything vs Mesa 26.2.5), readable driver copies in `src/`, `build-android.sh` |
| `android-src/` | sources of the Android-side pieces: EGL wrapper, gralloc, audio HAL + tools, lights HAL, buttons, pmutool, Audio Output app (`audioroute/`, prebuilt in android/system/app), A2DP volume wrapper (`a2dpgain/`), Bluetooth UART test tools (`bt-tools/`) |
| `kernel/out-of-tree/t4bt/` | Bluetooth plumbing module (uart3 node, clocks, reset/wake pins); details in [BLUETOOTH.md](BLUETOOTH.md) |
| `wifi/` | Wi-Fi notes, kernel patch, loader, supplicant build (AOSP wpa_supplicant_8), scan tool |
| `tools/oc/` | CPU clock scripts (800/1000/1200 MHz) |
| `gltests/` | GL test programs and benchmark scripts (`scripts/shadefast.sh`, `swipefast.sh`, `libdeploy.sh`) |
| `docs/` | Android 5.1, performance work (2026-12-23 = the big one), NAND DMA |

## Rebuilding

Toolchains used: clang/LLVM (kernel, `LLVM=1`), Android NDK r23c (API 19: Mesa, EGL wrapper, audio HAL,
tools, wpa_supplicant), NDK r30 (5.1 tools and EGL wrapper), AOSP `arm-eabi-4.8` gcc (gralloc and lights HAL: no-libc builds), an iOS 6.1 SDK +
cctools ld (only for the iOS app/tools).

**Kernel + modules:** `kernel/build-kernel.sh` (downloads 7.3.6 from kernel.org, applies the patch, builds
with `kernel/config`; `LEAN=1` starts from `lean.config`). Base: kernel.org Linux 7.3.6 plus the S5L8930 (Apple A4) platform from the
[archeYR/linux `apple-n90`](https://github.com/archeYR/linux/tree/apple-n90) mainline port (6.17-rc1, commit 8e79d535), forward-ported to 7.3 (`arch/arm/mach-s5l8930`, the n90/k48
device trees, clocksource, irqchip, USB PHY, UART), then our drivers: `drivers/block/t4nand` (NAND),
`drivers/gpu/drm/powervr_sgx`, `sound/arm/t4audio.c`, `drivers/mmc/host/sdhci-t4.c`, brcmfmac fixes for
Apple's BCM4329 firmware, Android logger/ashmem. `INSTALL=1 kernel/build-kernel.sh`
copies the new kernel to `boot/zImage-dtb` and every module to its place in `boot/initrd` (`lib/modules`: loaded by the ramdisk;
`lean/`: loaded by Android). Then `./install.sh boot-files`: the ramdisk brings its modules along, so the Android on the phone does
not have to be flashed again.

**Boot ramdisk:** edit `boot/initrd/` and run `./install.sh boot-files`. `boot/build-initrd.sh` packs it and writes its size into
the boot stub (`boot/build-t4stub.py` is the stub's source).

**Mesa:** `mesa/build-android.sh` (NDK r23c + meson; ~5 min; Thumb-2 -O2 with `mesa/hot-order.txt`) -> `mesa/build/out/`. The readable copies in
`mesa/src/` are for browsing; the patch is the source of truth. `mesa/egl.diff` and
`mesa/perf-2026-12-14.diff` are subsets of it (EGL changes; the CPU-cost-per-draw work), and so are `sgx-opaque-2026-12-23.diff` and
`sgx-mul8-2026-12-23.diff`.

**EGL wrapper:** `android-src/egl-wrapper/build.sh` (also collects the Mesa libs) -> `out19/system/lib`.

**Android 5.1 pieces:** `lollipop/build.sh` -> `lollipop/out/` (`CC48=` for gralloc).

**gralloc / audio HAL / lights / tools:** `build-kk.sh` / `build.sh` next to each source.

**Wi-Fi supplicant:** `wifi/supplicant/README.md` (AOSP KitKat sources, NDK r23c, `build.sh`).

**GPU microkernel:** built by The1TrueJoe/powervr_sgx `ukernel/build.sh`; the shipped one is the variant
the phone needs ("a2"), installed as `sgx535_ukernel.bin`.

**iOS app and tools:** `ios/app-src/build.sh`, `ios/tools/build.sh` (iOS 6.1 SDK). Signing happens on the
phone (`ldid -S`), the installer does it.

## Trying a new library on a running phone

Example: a new `libgallium-26.2.5.so` (the same works for `libEGL_t4sgx.so`, `libEGL_sgxmesa.so`):
```
adb push libgallium-26.2.5.so /t4ram/libgallium-26.2.5.so.new
adb push gltests/scripts/libdeploy.sh /t4ram/
adb shell /t4ram/busybox sh /t4ram/libdeploy.sh libgallium-26.2.5.so
```
`libdeploy.sh` keeps the old file as `/t4/NAME.prev`, re-binds every mount of it and restarts the
framework (~2 minutes). Benchmarks: `gltests/scripts/shadefast.sh 20 80 30` (fast status-bar flicks,
reports SurfaceFlinger fps and SystemUI HWUI frame times; needs `tdrag` from `gltests/` in /t4ram) and
`swipefast.sh`.

## Starting a system from the PC (without writing the phone's flash)

If the PC serves an ext4 image over the USB network when the ramdisk starts, the ramdisk uses it instead of the NAND: NBD export
`a` at 192.168.7.1:10809, with the same layout as the partition (`OS`, `<OS>/{root,system,data,GPU}`). This is how 5.1 was brought up;
the installer has no command for it. Phone in iOS with the boot files installed:
```
KEEP_IMG=1 DRY_RUN=1 PART_BYTES=2684354560 FW_DIR=<folder with uno.bin + uno.txt> ./install.sh flash-image   # work/linuxdata.img
# when the phone's network card (MAC 02:00:00:a4:00:02) shows up: PC address 192.168.7.1/24 on it, then
qemu-nbd -f raw -t -e 4 -x a -b 192.168.7.1 -p 10809 work/linuxdata.img
```
The PC has only a few seconds between the network card and the ramdisk's check, so script it. Only for 5.1: its `/t4/t4-usb.sh` leaves the USB
gadget alone on an NBD root, 4.4 would switch it to MTP and lose its disk.

Never `rmmod`/`insmod` powervr_sgx on a running system: reloading it wedges the GPU (power-cycle needed).

## NAND driver

`kernel/drivers/t4nand`: the H2FMI flash controller (DMA, both buses), Apple's VSVFL + YAFTL translation
layers (clean-room GPLv2, based on the n72-linux iPod touch 2G code), LwVM partition lookup (`LinuxSystem`
-> /dev/t4sys read-only, `Linux` -> /dev/t4data read-write), CDMA hardware AES. It shares the flash with
iOS: never write raw to /dev/t4data, only through the mounted filesystem. Speed work and switches:
docs/NAND-DMA-2026-12-14.md.

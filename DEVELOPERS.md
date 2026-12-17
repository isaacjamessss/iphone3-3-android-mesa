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
                  insmod t4nand (Apple VSVFL + YAFTL + LwVM, hardware AES, DMA) -> /dev/t4data
                  mount /dev/t4data (ext4, LwVM partition "Linux") on /t4
                  OS=$(cat /t4/OS) = kk44gpu
                  / (new root) = bind /t4/kk44gpu/root      (KitKat ramdisk + our init files + /t4 overlay)
                  /system      = bind /t4/kk44gpu/system    (plain directory: no squashfs page-fault stalls)
                  /data        = bind /t4/kk44gpu/data
                  /t4/kk44gpu/GPU exists -> insmod gpu-sched drm_exec drm_gpuvm powervr_sgx (once per boot!)
                  touch: PMU LDO on, t4-touch-input (userspace driver -> uinput)
                  usb0 = 192.168.7.2
                  switch_root -> Android /init
```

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
gralloc.samsungs5l8930.so (android-src/gralloc) + t4flip.ko (kernel/out-of-tree/t4flip): scanout
```

Performance notes: docs/PERF-MESA-2026-12-14.md (per-draw CPU cost, `debug.mesa.sgx.perf.*` switches).

## Repository map

| Path | What |
|---|---|
| `install.sh`, `scripts/` | the installer (each step is one script; `lib.sh` = shared ssh/phone helpers) |
| `image/` | NAND image helpers: `system-remove.txt` (what is removed from Google's /system), `sounds-list.txt`, `fixmodes.py`, `mksparse.py` |
| `android/root/` | Android `/` files: `init.t4.rc`, `default.prop`, `fstab.t4`, `ueventd.t4.rc`, `init.rc.patch` |
| `android/t4/` | the `/t4` overlay as it runs on the phone (binaries + scripts) |
| `android/system/` | small files added to `/system` (input config, feature XMLs, egl.cfg) |
| `android/gpu/` | prebuilt GPU libraries (`/system/lib` layout) |
| `boot/` | kernel (`zImage-dtb`), boot stub, boot ramdisk tree (`initrd/`), payload builder (`payload/`) |
| `ios/` | Ip4Boot.app (+ source), `ip4boot`, `kloader`, iOS helper tools (`t4-sparseput`, `devsize`, `t4-hfs`) |
| `kernel/` | `linux-7.3.6-iphone4.patch` (everything vs kernel.org 7.3.6), `config`, readable copies of our drivers, older diffs, `build-kernel.sh` |
| `mesa/` | `mesa-26.2.5-sgx.patch` (everything vs Mesa 26.2.5), readable driver copies in `src/`, `build-android.sh` |
| `android-src/` | sources of the Android-side pieces: EGL wrapper, gralloc, audio HAL + tools, lights HAL, buttons, pmutool, Audio Output app (`audioroute/`, prebuilt in android/system/app), A2DP volume wrapper (`a2dpgain/`), Bluetooth UART test tools (`bt-tools/`) |
| `kernel/out-of-tree/t4bt/` | Bluetooth plumbing module (uart3 node, clocks, reset/wake pins); details in [BLUETOOTH.md](BLUETOOTH.md) |
| `wifi/` | Wi-Fi notes, kernel patch, loader, supplicant build (AOSP wpa_supplicant_8), scan tool |
| `tools/oc/` | CPU clock scripts (800/1000/1200 MHz) |
| `gltests/` | GL test programs and benchmark scripts (`scripts/shadefast.sh`, `swipefast.sh`, `libdeploy.sh`) |
| `docs/` | NAND DMA / speed work, Mesa performance work |

## Rebuilding

Toolchains used: clang/LLVM (kernel, `LLVM=1`), Android NDK r23c (API 19: Mesa, EGL wrapper, audio HAL,
tools, wpa_supplicant), AOSP `arm-eabi-4.8` gcc (gralloc and lights HAL: no-libc builds), an iOS 6.1 SDK +
cctools ld (only for the iOS app/tools).

**Kernel + modules:** `kernel/build-kernel.sh` (downloads 7.3.6 from kernel.org, applies the patch, builds
with `kernel/config`). Base: kernel.org Linux 7.3.6 plus the S5L8930 (Apple A4) platform from the
[archeYR/linux `apple-n90`](https://github.com/archeYR/linux/tree/apple-n90) mainline port (6.17-rc1, commit 8e79d535), forward-ported to 7.3 (`arch/arm/mach-s5l8930`, the n90/k48
device trees, clocksource, irqchip, USB PHY, UART), then our drivers: `drivers/block/t4nand` (NAND),
`drivers/gpu/drm/powervr_sgx`, `sound/arm/t4audio.c`, `drivers/mmc/host/sdhci-t4.c`, brcmfmac fixes for
Apple's BCM4329 firmware, Android logger/ashmem. Copy the new `out/zImage-dtb` to `boot/` and the modules
to `boot/initrd/lib/modules/` (t4nand, squashfs, logger, t4flip, `sgx/*`) and `android/t4/` (`fuse.ko`,
`t4flip.ko`, `audio/snd-t4audio.ko`, `wifi/*.ko`): modules only load on the kernel they were built with.
Then `./install.sh boot-files` (kernel/ramdisk) and/or copy the changed `/t4` files with adb.

**Boot ramdisk:** edit `boot/initrd/` and run `./install.sh boot-files` (rebuilds `initrd.bin`; if it
grows past the stub's 1542115 bytes, `boot/build-initrd.sh` builds a matching stub with
`boot/build-t4stub.py`).

**Mesa:** `mesa/build-android.sh` (NDK r23c + meson; ~5 min) -> `mesa/build/out/`. The readable copies in
`mesa/src/` are for browsing; the patch is the source of truth. `mesa/egl.diff` and
`mesa/perf-2026-12-14.diff` are subsets of it (EGL changes; the CPU-cost-per-draw work).

**EGL wrapper:** `android-src/egl-wrapper/build.sh` (also collects the Mesa libs) -> `out19/system/lib`.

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

Never `rmmod`/`insmod` powervr_sgx on a running system: reloading it wedges the GPU (power-cycle needed).

## NAND driver

`kernel/drivers/t4nand`: the H2FMI flash controller (DMA, both buses), Apple's VSVFL + YAFTL translation
layers (clean-room GPLv2, based on the n72-linux iPod touch 2G code), LwVM partition lookup (`LinuxSystem`
-> /dev/t4sys read-only, `Linux` -> /dev/t4data read-write), CDMA hardware AES. It shares the flash with
iOS: never write raw to /dev/t4data, only through the mounted filesystem. Speed work and switches:
docs/NAND-DMA-2026-12-14.md.

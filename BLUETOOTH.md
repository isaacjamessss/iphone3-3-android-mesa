# Bluetooth guide

The normal install sets up Bluetooth, so there's nothing extra to download or compile. `./install.sh flash-image`
cuts the chip's patch out of your phone's own iOS (`/usr/sbin/BlueTool`, iOS 6.1.3) and gives Android your
phone's Bluetooth address.

**Android 5.1:** switching on and finding devices worked on the test phone (2026-12-23); pairing and music have **not been
confirmed** there yet. The rest of this page is about Android 4.4.

Tested on 4.4, 2026-12-16: scanning, pairing, **A2DP audio** (wireless headphones and speakers) and switching Bluetooth
off and on again.

## Using it (on the phone)

1. **Settings > Bluetooth**, switch it **On**.
2. Put your headphones or speaker in pairing mode. Tap **Search for devices**, then tap the device.
3. Music and other sounds now play on the device.

The phone shows up to other devices as **"Nexus 7"** (this name is built into the Bluetooth stack). To change
it, open **Settings > Bluetooth > menu > Rename phone**.

### Volume

KitKat can't set the volume on the headphones themselves (that needs AVRCP absolute volume, which came later).
Headphones without their own volume buttons can therefore sound quiet. To make up for it, the phone boosts
Bluetooth audio by **250 %** with a soft limiter, so loud parts don't clip. To change the boost (100 = off):

```
adb shell setprop persist.t4.a2dp.gain 180
```

The new value applies within about 2 seconds while music plays.

## Known limits

- **Without the patch, Bluetooth finds nothing.** If `flash-image` warned `no Bluetooth patch`, your iOS is not
  6.1.3 (the patch is cut from a fixed spot in its BlueTool). Bluetooth still switches on, but the radio can't
  hear any devices.
- Only A2DP audio and the standard KitKat profiles are available. There are no calls over Bluetooth (the port has
  no cellular support) and no microphone.
- Bluetooth and Wi-Fi share one chip package (BCM4329). Using both at the same time hasn't been tested much.

## How it works (developers)

- **Android 5.1** uses the same module, patch and `t4-bt.sh` with the stack of the Nexus 7 2012's 5.1.1 image (nakasi LMY47V)
  in `lollipop/system`: `bluetooth.default.so`, `audio.a2dp.default.so`, `libbluetooth_jni.so`, `libbt-vendor.so` and
  `Bluetooth.apk` (signed with the AOSP test key). The phone shows up as "iPhone4". No volume boost. The Nexus 4's 5.1.1 stack does not work: it is built for a CPU
  with `sdiv`, which the Cortex-A8 does not have.

- **Chip:** BCM4329C0 Bluetooth core (ROM "BCM4329C0", HCI 2.1+EDR) on the A4's **uart3** (0x82800000, VIC0
  IRQ 0x19), H4 at 3 Mbaud. Pins (from Apple's device tree): BT_RST_N = GPIO 0x100 (pin register 0xBFA00020,
  active low), BT_WAKE = GPIO 0x007 (0xBFA0001C), uart3 RTS = GPIO 0x800 (0xBFA00100). It shares power with
  Wi-Fi, so it needs no PMU writes.
- **Kernel:** `kernel/out-of-tree/t4bt` (`boot/initrd/lean/t4bt.ko`, `/t4/t4bt.ko` on the phone, loaded in `init.t4.rc` early-init) adds the uart3
  node to the live device tree (`samsung_tty`, "apple,s5l-uart" -> `/dev/ttySAC1`), a fixed 100 MHz UART clock,
  sets the RTS pin to its UART function, and registers an rfkill switch. It also hooks the port's
  startup/shutdown: **opening the tty resets the chip** (fresh at 115200) and closing it holds the chip in reset.
  This matters because mainline rfkill needs CAP_NET_ADMIN, which the Bluetooth app doesn't have, so
  `default.prop` sets `ro.rfkilldisabled=1`. `t4bt.ko` params: `auto_reset` (1), `bt_wake_on` (1 = BT_WAKE high
  while on).
- **`/t4/t4-bt.sh`** (service `t4-bt`) gives the tty and rfkill to the `bluetooth` user and links `/dev/ttyBT`
  (used by `bt_vendor.conf`).
- **Stack:** bluedroid from Google's Nexus 7 2012 KitKat KOT49H factory image: `bluetooth.default.so` (`/t4/hw`
  = `/system/lib/hw`), `libbt-hci`, `libbt-utils`, `libbluetooth_jni` (`/system/lib`), `libbt-vendor`
  (`/system/vendor/lib`, Broadcom, 3 Mbaud), the `etc/bluetooth` confs and `Bluetooth.apk`. The app is deodexed
  against the nakasi framework with smali/baksmali **2.1.3** (2.5.2 computes Dalvik field offsets wrongly) and
  signed with the AOSP test key, which is the platform key of the SDK image.
- **Patch:** `BCM43291A0_003.001.013.0220.0221_2ND` (for the N92 module, 37.4 MHz reference clock), 17062 bytes at
  BlueTool + 0x70a59 (sha256 `92719ab5...`). It's installed as `/system/etc/firmware/BCM4329C0.hcd`, and
  libbt-vendor downloads it after HCI_Reset. Running only the ROM firmware, inquiry returns 0 results.
- **A2DP:** the `a2dp` module in `android/t4/audio_policy.conf`. `audio.a2dp.default.so` is our wrapper
  (`android-src/a2dpgain`). It loads the Nexus 7 HAL (`audio.a2dp.nexus7.so`) and swaps the output stream's
  `write` for a soft-knee tanh compressor controlled by `persist.t4.a2dp.gain`.
- **Bring-up tools:** `android-src/bt-tools/t4hci.c` sends HCI straight through `/dev/mem` without a driver, and
  `bttty.c` sends raw HCI over a tty with RTS/CTS.

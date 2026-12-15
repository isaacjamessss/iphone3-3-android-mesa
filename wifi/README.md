# iPhone 4 (n92) Wi-Fi on mainline 7.3.6 + KitKat: BCM4329 via brcmfmac (2026-12-14)

Status: **built, not run on the phone.** Kernel side is modules only: no new zImage and no DT change.
The reference is the working iDroid 3.0 port (src/iDroid-kernel: `a4-sdio.c`, the bcm4329 dhd fixes and the
mmc core fixes, docs/SESSION-2026-11-26.md). Every quirk from that port is carried over (see the table).

**Android side (update 2026-12-14):** the nl80211 `wpa_supplicant` (AOSP KK wpa_supplicant_8) is now BUILT, not yet
installed: `supplicant/out/wpa_supplicant`, install notes in `supplicant/README.md` (the "Userspace blocker" section
below is historical). Kernel bring-up and scanning can still be tested without it, using `tools/t4-nlscan`.

## Driver choice: mainline brcmfmac, not the iDroid bcm4329 dhd

- brcmfmac supports the BCM4329 (core map 0x18011000 SDIO, 0x18003000 SOCRAM, 0x18002000 CM3, which matches what
  we enumerated) and uses BCDC with **BDC v2 / data offset** natively. That was iDroid fix #5.
  It also accepts sdpcm_shared v3 natively (`SDPCM_SHARED_VERSION 3`). It talks nl80211, which is what KitKat's
  wpa_supplicant_8 uses.
- The dhd 4.218 driver is about 60k lines written against the 2.6/3.0 API (wext, CSCAN private ioctls, old netdev,
  timer and kthread APIs). It only works with the patched 0.6.10 supplicant, and that supplicant cannot speak
  KitKat's `IFNAME=` control protocol. Porting it means more work and a worse result.
- The gaps between brcmfmac and Apple's 4.221 "minioctl" firmware are the ones the working dhd driver shows. Each is
  patched in brcmfmac (below):
  1. No `escan`. dhd/wl_iw used `iscan` + `iscanresults`, and iOS's AppleBCMWLANCore has no "escan" string either.
     **Fix:** fall back to iscan, merging the results into the escan buffer.
  2. The `auth` iovar is missing. dhd fell back to WLC_SET_AUTH. **Fix:** a generic iovar->ioctl fallback for
     auth, wpa_auth, wsec and wsec_key on the primary interface.
  3. bss_info version 108 (dhd `WL_BSS_INFO_VERSION 108`). brcmfmac accepted only 109. **Fix:** accept 108. The
     layout is the same apart from the trailing SNR, which is not read.
  4. The idle clock-off never wakes (dhd needed `dhd_idletime = 0`). **Fix:** new param `sdio_idletime`, default 0.
- What it costs: brcmfmac's other iovars are untested against this ROM firmware (fatal at init: `cur_etheraddr`,
  `ver`, `mpc`, `event_msgs`, `chanspecs`, `nmode`). All of them are used by dhd or by iOS with this firmware.

## Files

### Built modules (copies in `wifi/mainline/modules/`)
Built in `src/kbuild-73-wifi` (a reflink copy of kbuild-73-fast) for vermagic `7.3.6 SMP preempt mod_unload ARMv7 p2v8`.
No MODVERSIONS and no signing.
**Only for the non-debug kbuild-73-fast zImage** (`#10 SMP PREEMPT Mon Dec 14 11:03:48 CST 2026`). Do NOT load them on
the debug kbuild-73 kernel (PROVE_LOCKING changes the struct layouts and would oops).

| module | source path in src/kbuild-73-wifi | md5 |
|---|---|---|
| cfg80211.ko | net/wireless/ | c8946ecf146644fa00cc3f15d1b96738 |
| brcmutil.ko | drivers/net/wireless/broadcom/brcm80211/brcmutil/ | 08c688eaa220407f0226137f871f0407 |
| brcmfmac.ko | drivers/net/wireless/broadcom/brcm80211/brcmfmac/ | d3a256ee8cb452358355d98599ec2d8e |
| brcmfmac-wcc.ko | .../brcmfmac/wcc/ | b0151a4f4b81f55d3f09f58a21ba07f4 |
| sdhci-t4.ko | drivers/mmc/host/ | 4b58133d3a83c9c32505942e149509bc |

mac80211 is not needed: brcmfmac is a FullMAC driver.

### Load order and parameters (the order matters)
```
insmod cfg80211.ko
insmod brcmutil.ko
insmod brcmfmac.ko sdio_idletime=0 f2_blksz_4329=512      # the defaults are already these; written out for clarity
insmod brcmfmac-wcc.ko          # vendor ops; must be loaded BEFORE the card appears (Android has no modprobe)
insmod sdhci-t4.ko              # PMU gpio defaults, gate 0x24, GPIO6 reset pulse, SDHCI -> card -> brcmfmac probe
```
`android/t4-wifi-load.sh [MODDIR]` runs exactly this. It also prepares the firmware (next section).

sdhci-t4 parameters: `pmu=1` (apply the PMU gpio defaults), `multiblock=0` (single-block CMD53, as on iDroid),
`poll=0` (1 = no card IRQ, poll every 10 ms), `max_hz=25000000`, `brake_per_tick=64`, `storm_max=100000`.
The write-only `hold_reset` parameter is a rescue: `echo 1 > /sys/module/sdhci_t4/parameters/hold_reset`.
brcmfmac parameters: `sdio_idletime` (new, default 0), `f2_blksz_4329` (new, default 512 = dhd; upstream is 128),
`debug=0x...` (upstream message mask; without CONFIG_BRCMDBG only the error and info levels exist).

### Firmware placement
brcmfmac requests `brcm/brcmfmac4329-sdio.apple,n90.bin`, then `brcm/brcmfmac4329-sdio.bin`, and the same names
with `.txt` for the nvram. The phone already has the Apple 4.221.90.5 firmware and the nvram **with its real
macaddr** in `/system/etc/firmware/{fw_bcm4329.bin,nvram.txt}`. These are the same files as wifi/firmware/uno.bin and
uno.txt plus `macaddr=`. The load script copies them on the phone to `/data/misc/wifi/firmware/brcm/` and runs
`echo -n /data/misc/wifi/firmware > /sys/module/firmware_class/parameters/path`. That path is tried before /lib/firmware.
The MAC never leaves the phone. Without `macaddr=` the firmware does not start the radio and F2 never becomes ready
(iDroid root cause #1).

### Device tree
**None needed.** sdhci-t4 binds to fixed SoC addresses like t4nand: SDHCI PA 0x80000000, IRQ 0x26 = VIC1 line 6
(mapped through the VIC1 irq domain), PMGR gate reg 0xBF1010A0, GPIO6 pin 0xBFA00018, I2C0 0x83200000.
So no `n90-wifi.dtsi` was written. brcmfmac uses in-band SDIO interrupts (the iPhone 4 has no OOB line), so it needs
no DT node either. **No reboot or new kernel is needed**: modules only.

### Source changes (src/linux-7.3; full diff in `wifi/mainline/kernel-wifi.patch`; originals kept as `*.pre-wifi`)
- NEW `drivers/mmc/host/sdhci-t4.c`: the A4 SDIO host. It carries over a4-sdio.c (PMU table 2026-12-07,
  gate/reset sequence, PIO, NO_MULTIBLOCK) and the two iDroid mmc core fixes, done from the host side:
  - CIS has no FUNCE: `max_dtr = 0` would stop the SD clock. The host `init_card()` sets `card->quirk_max_rate =
    25 MHz`, and the core does `min_not_zero(cis.max_dtr, quirk_max_rate)`. High speed is off, so this matches
    iDroid's `hs=0`.
  - IRQ storm brake: `MMC_CAP2_SDIO_IRQ_NOTHREAD`, so there is no RT ksdioirqd. If more than 64 IRQs arrive in one
    jiffy, the card IRQ re-arm (`ack_sdio_irq`) waits one tick. A hard guard holds the chip in reset after 2 s
    above 100k IRQ/s. brcmfmac also clears the dongle's intstatus inside its IRQ handler, which dhd did not.
  - PMU: each register is read first, written only if the masked value differs, read back, and logged.
    The values are the known-good table only: 0x52 |= 0x02, 0x54 = 0x49, 0x55 &= ~0x02, 0x57 = 0x80, 0x58 = 0x0b,
    0x59 = 0xbb.
- `drivers/mmc/host/Kconfig`, `Makefile`: `MMC_SDHCI_T4`.
- `brcmfmac/bcmsdh.c`: no-FUNCE defaults per function (F1 max_blksize 64, others 512, enable_timeout 1 s), which are
  the iDroid sdio.c values. New param `f2_blksz_4329` (default 512).
- `brcmfmac/sdio.c`: new param `sdio_idletime` (default 0 = never idle the backplane clock).
- `brcmfmac/fwil.c`, `fwil.h`: if a firmware error comes back for `auth` / `wpa_auth` / `wsec` / `wsec_key` (bsscfg 0 /
  ifidx 0 only), retry with WLC_GET/SET_AUTH 21/22, WPA_AUTH 164/165, WSEC 133/134, SET_KEY 45.
- `brcmfmac/cfg80211.c`, `cfg80211.h`: iscan fallback. If the `escan` iovar returns a firmware error, use `iscan` from
  then on (same wl_scan_params v1 layout; ISCAN_REQ_VERSION 1). A delayed work polls `iscanresults` every 250 ms
  (and at once on WLC_E_SCAN_COMPLETE), 1500-byte pages because BCDC carries 1518 bytes at most. PARTIAL means
  iscan CONTINUE, PENDING means poll again, SUCCESS means report through the normal escan completion. bss_info v108
  is accepted. The 10 s escan timeout still applies.

### Config changes (src/kbuild-73-wifi/.config only; the original is `.config.pre-wifi`)
- `CONFIG_MMC_SDHCI_T4=m`. That is the only change I made. cfg80211, brcmfmac, BRCMFMAC_SDIO and BCDC were already `=m`/`y`
  in kbuild-73-fast. HZ stays 100, non-debug.
- olddefconfig also added `# CONFIG_SND_T4AUDIO is not set`. That is the sound agent's new symbol (default n), not mine.

### Android files (`wifi/mainline/android/`, none installed)
- `t4-wifi-load.sh`: prepares the firmware, loads the modules in order, waits for wlan0. Uses /t4ram/busybox.
- `init.t4-wifi.rc`: fragment to append to init.t4.rc. It creates the dirs (/data/misc/wifi/sockets,
  /data/misc/dhcp), sets `wifi.interface=wlan0`, adds the service `t4-wifi-load` (late_start), `wpa_supplicant`
  (variant A = AOSP KK, `-g@android:wpa_wlan0` + init socket `wpa_wlan0`; variant B = upstream hostap with a global
  socket at /data/system/wpa_supplicant/wlan0), `dhcpcd_wlan0` and `iprenew_wlan0`.
- `wpa_supplicant.conf`: template for /system/etc/wifi/.
- KitKat HAL facts (from kk/system/lib/libhardware_legacy.so): service name `wpa_supplicant`. Conf
  /data/misc/wifi/wpa_supplicant.conf (copied from /system/etc/wifi/). The ctrl socket is
  `/data/system/wpa_supplicant/<iface>` if that dir exists, else `@android:wpa_<iface>`. Commands are prefixed
  `IFNAME=wlan0`, and events must carry `IFNAME=wlan0`. The HAL just sets `wlan.driver.status=ok` (no insmod in this
  emulator-built HAL). `android.hardware.wifi.xml` is already in the kk44 image. `/sys/module/wlan/parameters/fwpath`
  does not exist (netd firmware reload fails, but KK only logs that).
- `tools/t4-nlscan` (+ .c): a static ARM nl80211 scanner without libnl (zig/musl, 30 KB) for testing without a
  supplicant. Exit 0 = scan done, 2 = aborted, 3 = no result event within 20 s.

### Userspace blocker (download needed, not done)
The kk44 image's `/system/bin/wpa_supplicant` is the ICS-era 0.6.10 wext/CSCAN build. It cannot work with KitKat
(no `IFNAME=` protocol) and it cannot work with brcmfmac either (WEXT compat would need `CONFIG_CFG80211_WEXT`, i.e. built-in
WEXT_CORE, i.e. a new zImage). Nowhere on disk is there wpa_supplicant or hostap source, nor ARM libnl. Pick one:
- A (preferred): AOSP `external/wpa_supplicant_8` (kitkat-release) + `external/libnl` (or libnl-headers + libnl_2),
  built with NDK r23c (~/Android/android-ndk-r23c, API 19) using the Android .config (CONFIG_DRIVER_NL80211,
  CONFIG_CTRL_IFACE=y, ANDROID). Use init variant A.
- B: upstream hostap 2.10/2.11 + libnl 3.x source, static via `zig cc -target arm-linux-musleabi`
  (`CONFIG_DRIVER_NL80211=y CONFIG_LIBNL32=y CONFIG_CTRL_IFACE=y`, no dbus). Use init variant B and create
  /data/system/wpa_supplicant (0770 wifi).
Either way, a dhcpcd is already in /system/bin (KK's).

## On-phone test plan (safest first; nothing below has been run)
Prerequisites: KitKat from NAND on the **kbuild-73-fast** kernel, adb over usb0 (192.168.7.2:5555).
Have a rescue ready (see step 6).

0. **Check the kernel** (read-only):
   `adb shell cat /proc/version` must show `#10 SMP PREEMPT Mon Dec 14 11:03:48 CST 2026`, and
   `adb shell ls /proc/lockdep` must say "No such file" (if it exists, this is a debug kernel: STOP).
   `adb shell cat /proc/modules` shows what is already loaded.
   `adb shell ls -l /system/etc/firmware/` must list fw_bcm4329.bin (271938 bytes) and nvram.txt (with macaddr).
1. **Push** (no side effects): `adb shell mkdir -p /data/local/tmp/wifi`, then
   `adb push wifi/mainline/modules/*.ko /data/local/tmp/wifi/`,
   `adb push wifi/mainline/android/t4-wifi-load.sh wifi/mainline/tools/t4-nlscan /data/local/tmp/wifi/`,
   `adb shell chmod 755 /data/local/tmp/wifi/t4-nlscan /data/local/tmp/wifi/t4-wifi-load.sh`.
2. **cfg80211, brcmutil, brcmfmac, wcc** (no hardware access yet): load them one at a time with the insmod lines above,
   with `adb shell dmesg | tail` after each. Expect `brcmfmac: ...` and nothing else (there is no SDIO card yet).
   If an insmod gives "Unknown symbol" or "disagrees about version", this is the wrong kernel: stop.
3. **sdhci-t4** (first hardware access; this is the step that can hang the phone, see Risks). Run
   `adb shell 'dmesg -c >/dev/null; insmod /data/local/tmp/wifi/sdhci-t4.ko; sleep 3; dmesg'`.
   Success looks like:
   - `PMU gpioN ... -> ... (readback ..)` lines, or `(ok)`
   - `sdhci-t4: gate 0x24 on`
   - `caps 0x69a530b0 ver 0x0002`
   - `init_card: quirk_max_rate 25000000`
   - `mmc0: new SDIO card at address 0001`
   - `brcmfmac: F1/F2: no CIS max block size, using 64/512`
   - then the firmware loads: `brcmfmac: brcmf_fw_alloc_request: using brcm/brcmfmac4329-sdio for chip BCM4329/...`
   - `Firmware: BCM4329/4 wl0: ... 4.221.90.5`
   - `wlan0` appears: `ls /sys/class/net`.

   Firmware loading needs the firmware path. Either run steps 2 and 3 through `sh t4-wifi-load.sh` (it does the copy
   and sets the path), or before step 3 run `mkdir -p /data/misc/wifi/firmware/brcm`, copy the two files under the
   brcmfmac names, and `echo -n /data/misc/wifi/firmware > /sys/module/firmware_class/parameters/path`.

   Watch the IRQ rate. `grep mmc0 /proc/interrupts` twice, 1 s apart, should be below ~100 when idle.
4. **Interface up + scan:** `ifconfig wlan0 up` (or `netcfg wlan0 up`), then
   `/data/local/tmp/wifi/t4-nlscan wlan0`. Expect `brcmfmac: ... firmware has no escan, using iscan` once, then a
   list of BSSIDs/SSIDs. Run it 2 or 3 times.
5. **Open network join** (optional, needs `iw`, which is not on the phone). The real join test needs the supplicant
   (blocker). Once a supplicant is installed, install init.t4-wifi.rc + the wpa_supplicant.conf template and toggle
   Wi-Fi in Settings. Logs: `logcat -s wpa_supplicant WifiStateMachine WifiHW`, plus `dmesg | grep brcmf`.
6. **Rescue / unload:**
   - Storm or wedge: `echo 1 > /sys/module/sdhci_t4/parameters/hold_reset`. Raw equivalent (iDroid rescue):
     `/t4ram/busybox devmem 0xBFA00018 32 0x212`.
   - Unload: `rmmod brcmfmac_wcc` is not possible while brcmfmac is in use. Use `rmmod sdhci_t4` first (card
     removed, chip held in reset), then `rmmod brcmfmac_wcc brcmfmac brcmutil cfg80211`. A reload (insmod sdhci-t4
     again) re-pulses the reset. Unload/reload is untested; if in doubt, reboot.

**Capture on failure:** `dmesg` (all of it); `cat /proc/interrupts`; `cat /proc/modules`;
`ls /sys/bus/sdio/devices; cat /sys/bus/sdio/devices/*/{vendor,device}`;
`cat /sys/kernel/debug/mmc0/ios` (clock, bus width); `/t4ram/busybox devmem 0xBF1010A0` (gate) and
`/t4ram/busybox devmem 0xBFA00018` (0x213 = chip running). For a brcmfmac failure, reload with `debug=0x...`
(only the error and info levels exist without CONFIG_BRCMDBG).

## Risks / open questions
- **Hang risk, step 3:** the PMU is written over polled I2C0 with no arbitration. If a userspace `pmutool` (touch
  start in the initrd, battery or backlight scripts if any run under KK) talks to I2C0 at the same moment, the
  transactions can interleave and a value could land in the wrong PMU register (see the PMU incident, feedback-pmu-writes).
  Make sure nothing uses pmutool while sdhci-t4 loads.
  Alternative: `insmod sdhci-t4.ko pmu=0` after doing the same values by hand with the flock'd pmutool:
  `pmutool set 0x52 0x02`, `pmutool w 0x54 0x49`, `pmutool clr 0x55 0x02`, `pmutool w 0x57 0x80`,
  `pmutool w 0x58 0x0b`, `pmutool w 0x59 0xbb`. These are the known-good iDroid values, and on a DFU/openiBoot boot most
  of them are already set. The sound agent may also add an I2C0 user (the CS42L61 codec is on I2C0): coordinate.
- A wedged chip could still hold DAT1 low and storm. The brake and guard should catch it; if not, use `hold_reset`/devmem.
- If a firmware iovar is missing at init (`cur_etheraddr`, `ver`, `mpc`, `event_msgs`, `chanspecs`, `nmode` are fatal),
  probe fails cleanly with a `brcmf_...` error. That would need another fallback patch.
- iscan paging (CONTINUE semantics) follows wl_iw and is untested. If scans time out after 10 s, the results so far are
  still reported.
- `join` iovar: brcmfmac falls back to WLC_SET_SSID by itself. Missing `assoc_info` iovars are only logged.
  `sup_wpa` (in-dongle supplicant, "idsup" firmware) is set to 0 by brcmfmac when the host does the 4-way handshake;
  watch for "sup_wpa" errors.
- F2 block size 512 (dhd) vs 128 (upstream for 4329): try `f2_blksz_4329=128` if frames corrupt. Multi-block stays off
  (`multiblock=1` to retest).
- Power management: brcmfmac sets PM (power save) via ioctl. If the link drops or is slow, try `iw wlan0 set
  power_save off`, which needs iw, or a brcmfmac patch.
- Suspend is not supported (no CONFIG_SUSPEND), so there is no WoWL issue.
- Unload/reload of sdhci-t4 is untested (sdhci_remove_host + the devm host freed with the platform device).
- Userspace supplicant: see the blocker above.

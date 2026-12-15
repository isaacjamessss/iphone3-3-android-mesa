# iPhone 4 audio on mainline 7.3 + Android 4.4 KitKat (2026-12-14, built offline, NOT run yet)

## Approach (why)
Option (a+): a straight port of the iDroid `t4-audio.c` driver that plays music on ICS
(`src/iDroid-kernel/drivers/char/t4-audio.c`, byte-identical to the copy in
`reference/ics-idroid-2026-12-14/idroid-kernel-all.patch`), packaged as a loadable module. The
**codec/clock bring-up stays in userspace** exactly as on ICS (`t4-beep INITONLY` via /dev/mem), so the
proven recipe is reused unchanged. The module also registers a plain **ALSA card `t4audio`**
on the same engine, which sets up option (b) later.
- Why not ASoC now: mainline has no I2C driver for the A4 I2C0 (0x83200000), and that bus is shared with the
  PMU, which userspace `pmutool`/`t4-beep` drive directly through /dev/mem (with flock `/dev/.pmutool.lock`). A kernel
  I2C master on the same controller would race them. A real ASoC codec driver needs a kernel i2c bus driver first,
  and then all PMU users would have to move to the kernel too. CDMA DMA is still unsolved: I2S never raises DMA requests,
  and the DCR bit7 poke crashed iDroid.
- Path to (b): the ALSA PCM ops (`open/prepare/trigger/pointer`) are already what a dmaengine PCM needs. Swap
  the hrtimer feeder for CDMA (pid 0x1a, FIFO 0x84500410), then add an i2c bus driver plus a CS42L61 codec driver and
  move the `t4-beep` table into it.
- No device tree change is needed. Like `t4nand`, the module ioremaps fixed addresses (I2S0 0x84500400, PMGR gate
  0x21 register 0xBF101094 read-only). So no `n90-audio.dtsi` was created.

## 1. Artifacts
| What | Path |
|---|---|
| Kernel module | `src/kbuild-73-audio/sound/arm/snd-t4audio.ko` (copy: `sound/mainline/android/root/t4/audio/snd-t4audio.ko`, md5 f328e5db…) |
| KitKat HAL | `sound/mainline/android/hal/out/system/lib/hw/audio.primary.samsungs5l8930.so` (+ identical `audio.primary.default.so` fallback) |
| Codec/I2S init tool | `sound/mainline/android/root/t4/audio/t4-beep` = the exact ICS-flash binary (md5 175f91e7…, static) |
| Scripts | `root/t4/audio/t4-audio-init.sh`, `t4-audio-route.sh` (same file), `t4-audio-ctl.sh` |
| init / ueventd | `root/init.t4-audio.rc`, `root/ueventd.t4-audio.rc.lines` |
| Policy | `system/etc/audio_policy.conf` (one primary output: speaker + wired headset/headphone, no inputs) |
| ALSA test player | `root/t4/audio/t4pcmplay` (dlopens the phone's libtinyalsa.so; KK has no tinyplay) |
| Test tone | `root/t4/audio/tone-440-5s.raw` (S16LE stereo 44.1k) |

**Modules alone are enough. No new kernel is needed** *if* the phone runs the `kbuild-73-fast` or
`kbuild-73-hz1000` zImage. Both are non-debug with the same struct layouts, and the module is HZ-independent.
SND, SND_PCM and HIGH_RES_TIMERS are already `=y`, and the clockevent is oneshot, so hrtimers are high-res.
The vermagic is `7.3.6 SMP preempt mod_unload ARMv7 p2v8`, with no MODVERSIONS and no signing.
**Do NOT load it on a `src/kbuild-73` (debug/lockdep) kernel.** The vermagic matches, but spinlock layouts
differ, which means silent memory corruption. Rebuild in a matching tree for that kernel.

### Load order / params
1. (boot) `t4-audio` service → `t4-audio-init.sh spk` does: `insmod /t4/audio/snd-t4audio.ko` → wait for `/dev/t4audio`
   → `t4-beep` (NCO0 1.4112 MHz, gate, codec reset, iOS table, I2S0 start TXCON 0x03000001) → speaker amp sequence while
   silence streams (07=ce, 500 ms, 67=00, 200 ms).
2. `t4-audio-ctl` service (FIFO /dev/t4-audio-ctl: `spk`/`hp`).
3. mediaserver loads `audio.primary.samsungs5l8930.so` → `/dev/t4audio` (default) or ALSA.

Module params (`/sys/module/snd_t4audio/parameters/`, rw unless noted): `period_us=80`, `fifo_target=15` (≤15:
the 4-bit level field wraps at 16), `max_queue=32256` frames (/dev/t4audio write-ahead; lower = less latency,
more underruns), `check_gate=1` (refuse with -EIO if I2S0 gate 0x21 is off, which avoids touching an unclocked block),
`alsa=1` (ro). `cat /dev/t4audio` = stats (frames, underruns, starved, maxgap, gap histogram, owner, pcm_frames,
periods, gate, hres_ns (1 = high-res timers active)). `/dev/t4audio` and ALSA are mutually exclusive (EBUSY).

HAL properties: `persist.t4.audio.backend` = `dev` (default) | `alsa`; `persist.t4.audio.period` (1024),
`persist.t4.audio.periods` (4), `persist.t4.audio.card` (default: found in /proc/asound/cards);
`persist.t4.audio.autoroute=1` forwards AudioFlinger `routing=` to /dev/t4-audio-ctl (default off: no jack
detection, so Android always says "speaker").

### Install into the KK image (not done; the image is shared)
Into `nand/images/lp51/stage/kk44gpu/` (and `kk44/`), root-owned (`chown 0:0`):
- `root/t4/audio/*` → `root/t4/audio/`; `root/init.t4-audio.rc` → `root/`; add `import /init.t4-audio.rc` to `root/init.t4.rc`.
- Append `root/ueventd.t4-audio.rc.lines` to `root/ueventd.t4.rc`.
- `hal/out/system/lib/hw/*.so` → `system/lib/hw/`; `system/etc/audio_policy.conf` → `system/etc/` (keep the goldfish
  one as `.pre-audio`; it references a missing r_submix module).
- Then `nand/images/mkimage.sh` plus the normal install (owned by the other session).

## 2. Source / config changes
- NEW `src/linux-7.3/sound/arm/t4audio.c` (copy at `sound/mainline/kernel/t4audio.c`). Changes from iDroid:
  `hrtimer_setup`, module (loadable + unloadable), spinlock around engine state, gate check, `max_queue`,
  ALSA PCM front end, no `switch` h2w (not in mainline; it was disabled anyway).
- `src/linux-7.3/sound/arm/Kconfig` (+`config SND_T4AUDIO`) and `sound/arm/Makefile` (+2 lines), with backups
  `Kconfig.pre-audio` and `Makefile.pre-audio`. The diff is in `sound/mainline/kernel/sound-arm-Kconfig-Makefile.diff`.
- Config, only in `src/kbuild-73-audio` (= copy of kbuild-73-fast, olddefconfig changed nothing else):
  `CONFIG_SND_T4AUDIO=m`. That is the only change. HZ=100 and non-debug are unchanged; `.config.pre-audio` is kept.
- NEW `sound/mainline/android/**` (HAL source and build.sh, scripts, rc, policy, t4pcmplay source and build.sh).
- HAL ABI: hand-written AOSP 4.4 `audio.h` subset. Layout verified against the phone's own
  `kk44/sys/lib/libaudioflinger.so` (`common.version` must equal 0x0200; offsets 68/76/80/128/132 enforced by
  `_Static_assert`). All imported symbols were checked against the KK libc/libdl/liblog/libm.

## 3. On-phone test plan (safest first)
Nothing in this path writes PMU registers. The codec writes are the iOS-captured table, the same as on ICS.
The only hang risks are listed in each step.
0. Confirm the running kernel: `adb shell cat /proc/version` should be the fast/hz1000 build (see §1). Push the files:
   `adb push sound/mainline/android/root/t4/audio /data/local/tmp/audio` (testing from /data before installing).
1. **Module only**: `insmod /data/local/tmp/audio/snd-t4audio.ko; dmesg | grep t4audio; cat /dev/t4audio; cat /proc/asound/cards`.
   Expect `t4audio: /dev/t4audio + ALSA card t4audio (… timer resolution 1 ns), gate21 0x…` and card ` 0 [t4audio ]`.
   Risk: none (MMIO is only read: PMGR gate). Unload test: `rmmod snd_t4audio` (supported).
   Before init, `cat tone > /dev/t4audio` must fail with EIO (gate check) unless gate 0x21 is already on.
2. **Codec + I2S init** (as root): `cd /data/local/tmp/audio; sed 's#/t4/audio#/data/local/tmp/audio#g' t4-audio-init.sh > i.sh; /t4/busybox sh i.sh spk; cat /dev/t4-audio-init.log`.
   Expect `codec id 42 a6 10`, `codec table verified on pass N`, `t4-audio-init: codec+I2S0 running`, and the final RDREG
   `07=ce 67=00 6f=84`. If the I2C reports NACKs or timeouts, capture the log. A codec NACK is recovered by re-running
   (reset pulse). Risk: the I2C0 bus is shared with the PMU. Do not run while `pmutool` is busy (flock protects only
   flock users). Initrd tools started before switch_root use another /dev, so their lock file differs.
3. **Raw tone, misc path**: `cat tone-440-5s.raw > /dev/t4audio; cat /dev/t4audio`. Expect 5 s of 440 Hz on the speaker,
   stats `frames ~220500`, `underruns` small, `starved` ~0, `hres_ns 1`. Headphones: `echo` route via
   `/t4/busybox sh i.sh hp` and then the tone again.
   On silence, capture `cat /dev/t4audio`, `t4-beep RDREG=06,07,0a,0c,10,1b,22,44,45,67,6f` (read-only, safe while
   streaming), and `PEEK=84500400:16,bf101094:1` via t4-beep.
4. **ALSA path**: `./t4pcmplay - 0` (tone) and `./t4pcmplay tone-440-5s.raw`. Expect the same tone, `0 write errors`, and
   in `cat /dev/t4audio`: `owner pcm` during play, `periods` growing. While a PCM is open, /dev/t4audio writes give EBUSY (expected).
5. **HAL**: install the .so files and the policy (remount /system rw or rebuild the image), `stop media; start media` (or reboot),
   then `logcat -s t4audio_hal AudioFlinger AudioPolicyManagerBase`. Expect `iPhone 4 audio HAL (API 2.0) opened` and
   `output stream opened: … backend /dev/t4audio`. If you see `wrong audio hw device version`, the HAL was not loaded (check the file name
   against `getprop ro.hardware`; the `.default` copy is the fallback). Test with Settings > Sound volume sliders and touch sounds
   (KK image has no Music app or ringtones: push an .ogg/.mp3 and open it from a file manager if one is installed).
   ALSA backend: `setprop persist.t4.audio.backend alsa; stop media; start media`.
6. Boot integration: install per §1, reboot, check `/dev/t4-audio-init.log`, and `echo hp > /dev/t4-audio-ctl` / `echo spk > …`.

## 4. Risks / open questions
- Kernel-match risk (above). If the phone runs the debug `kbuild-73` kernel, rebuild the module there first.
- The speaker amp only comes up if enabled while audio streams (init does that). After long idle the amp state is
  unknown on KK. If the speaker goes quiet after standby, re-run `echo spk > /dev/t4-audio-ctl`.
- Quality is still the ICS PIO quality: ~12.5k timer IRQs/s and occasional crackles/micro-skips (unexplained on ICS,
  see docs/SESSION-2026-11-28-SOUND.md). Tunables: `period_us`, `fifo_target`. In ALSA mode, underruns are reported
  as ALSA xruns, which helps diagnosis. A real fix needs CDMA or an I2S FIFO IRQ (IRQ 0x57, bits unknown).
- dev backend latency: up to 0.74 s of write-ahead (as on ICS). Lower it with `max_queue` (e.g. 4096 = 93 ms) or use the ALSA backend.
- There is no jack detection (Mikey CD3282 @0x39 is not reverse-engineered), no mic, and no `h2w` switch (Android switch class is not in mainline).
- The codec drifts sometimes (regs revert). t4-beep verifies and rewrites at init only. Re-run the init if audio turns silent.
- KK ueventd must create `/dev/t4audio` 0666 (added line). `/dev/snd/*` is already `0660 system audio` (mediaserver is in `audio`).
- Not verified on hardware: everything. The ALSA front end and the KK HAL are new code. The misc path and t4-beep are the ICS-proven code.

# BCM4329 firmware upload on mainline 7.3 (brcmfmac + sdhci-t4): debug notes, 2026-12-14

## ROUND 3 (after dl2.txt): read this first

### What went wrong in round 2: my read check ran before the backplane had a clock
In dl2 the very first backplane read was my new `pre-chip-attach` check (the `CMD53 R F1 0x08000` at request
#217). It ran right after brcmfmac had written CHIPCLKCSR = 0x28 (FORCE_HW_CLKREQ_OFF | ALP_AVAIL_REQ),
**before** `brcmf_sdio_buscoreprep()` waits for ALP and forces it (0x21). With the hardware clock request
forced off and no ALP, the backplane has no clock. So the read never got data: `DATA_TIMEOUT` with rd_act=1,
and then the SDIO core was wedged (every later read timed out, the window read back as 0xffffff00, then -5).
Upstream's "F1 signature read" at the same spot is a `pr_debug()`, and its argument (the read) is only evaluated when
debugging is on. That is why round 1 got through. **The guard was not the cause**: it drained 0 words and
changed nothing (prnsts 1fff0000 -> 1fff0000). The cached-window "MISMATCH" (0x18000000 vs 0) is harmless:
brcmfmac's cache starts at 0.

Side result: **one SDHCI data timeout on this controller takes 5.23 s** (measured 5232684 µs, three times). That is
exactly the "~5.3 s" before the original `-110`, so the original failure was one data timeout on the first RAM write.

### Round 3 changes (built, not run)
- The check moved into `buscoreprep`, after FORCE_ALP + 65 µs (`t4dl after-force-alp: ...`). The second one
  (`post-chip-attach`) stays and only runs if chip_attach succeeded. No other backplane access was added before
  the clock is up. The diag dumps run with FORCE_ALP (attach) or CLK_AVAIL (download) set.
- **capabilities_ext fix kept** (chip.c: only read for chipcommon rev >= 35).
- sdhci-t4 `fifo_guard` now **defaults to 0 (off)**. 1 = only before the next request after a real data error; 2 =
  also when the buffer says data is available (the round 2 behaviour).
- brcmfmac `t4_lag_fix=1` stays. It only acts on the exact one-word-lag pattern (2nd chipid correct and caps ==
  chipid). Then it pops one SDHCI buffer word and rechecks.
- Result markers for the script: `t4dl RESULT attach-failed`, `t4dl RESULT download-failed (err)`,
  `t4dl RESULT download-ok (0)`.
- `android/t4-wifi-load.sh` now tries **variants in sequence, only while the chip stays readable**:
  - **A**: defaults plus `$T4_BRCMF_PARAMS` / `$T4_SDHCI_PARAMS`.
  - If A gives `download-failed`, it runs `$T4_VARIANTS` (default `B C D E`). For each one it puts the brcmfmac
    parameters back to defaults and sets the variant's own through /sys, then does `rmmod sdhci_t4` (CCCR
    ABORT+RES, GPIO6 held low), then `insmod sdhci-t4.ko reset_ms=500 [variant sdhci params]`.
  - B `t4_dl_force_alp=1` · C `ramrw_chunk=64` (byte mode) · D sdhci `max_hz=12000000` ·
    E upstream sequence (`t4_d11_reset=1 t4_upstream_attach=1 t4_dl_passive=0`).
  - It stops on the first of:
    - wlan0 (success)
    - `download-ok` with no wlan0 within 30 s (a later stage, where the variants make no difference)
    - `attach-failed`, or `READS WRONG` that was not `reads FIXED` (chip unreadable: reboot)
    - no RESULT within 90 s
  - Each attempt's kernel log is appended to **`/data/local/tmp/wifi/wifi-try.log`**, with a
    `t4-wifi: === variant X ===` marker before each attempt, so dmesg overflow does not lose anything.
    `T4_VARIANTS=""` turns the retries off.

Modules (`wifi/mainline/modules/`): `brcmfmac.ko` md5 abb877c79c186db22c989c12bdf1c467, `sdhci-t4.ko`
md5 fb6323fe408323c873ecae706c4e0805. Older builds: `*.ko.round2`, `*.ko.prev` (round 1), `*.ko.orig` (before my
changes). cfg80211/brcmutil/brcmfmac-wcc unchanged.

### Next fresh boot: run exactly this
```
cd <the development tree>
adb shell mkdir -p /data/local/tmp/wifi
adb shell rm -f /data/local/tmp/wifi/wifi-try.log
adb push wifi/mainline/modules/cfg80211.ko wifi/mainline/modules/brcmutil.ko wifi/mainline/modules/brcmfmac.ko \
         wifi/mainline/modules/brcmfmac-wcc.ko wifi/mainline/modules/sdhci-t4.ko \
         wifi/mainline/android/t4-wifi-load.sh /data/local/tmp/wifi/
adb shell '/t4ram/busybox dmesg -c >/dev/null; /t4ram/busybox sh /data/local/tmp/wifi/t4-wifi-load.sh; /t4ram/busybox dmesg > /data/local/tmp/wifi/dl3.txt'
adb pull /data/local/tmp/wifi/wifi-try.log wifi/mainline/dl3-try.log
adb pull /data/local/tmp/wifi/dl3.txt wifi/mainline/dl3.txt
grep -E 't4-wifi:|t4dl|sdhci-t4 (ERROR|guard|fifo)' wifi/mainline/dl3-try.log
```
This takes up to about 8 minutes if every variant runs. The script prints `variant X -> wlan0|later|fail|unreadable|timeout`.

What to look for (variant A first):
- `t4dl after-force-alp: ... chipid 0x09944329 ... -> reads OK`, and the same at `post-chip-attach` and `attach`
- no `DATA_CRC` at the old request #244 (the capabilities_ext read is gone)
- dumps: SOCRAM 0x80e `UP`, ARM 0x82a `IN RESET`, idhigh core ids correct
- selftest 1-8 pass -> `firmware written OK` -> `verify: ... 0 mismatches` -> `RESULT download-ok` -> wlan0.
  If it is `later`: the download now works and the problem moved to F2 / firmware start. Send the log.
- If A `fail`s, the variant lines show which variant (if any) gets the download through and whether the chip
  stayed readable across the rmmod/insmod reset. That chip reset result is worth reporting on its own.

---


## ROUND 2 (after dl1.txt)

### What dl1 shows
**The RAM is not the problem. Every PIO read returns the previous read's word** (a one-word lag in the
A4 SDHCI read buffer). Lining up the `dl-alp` dump by register shows it:

| printed as | value | is really |
|---|---|---|
| chipid [0x000] | 0x00000001 / 0x00010000 | the value of the read before |
| cc_caps [0x004] | **0x09944329** | **chipid** (BCM4329 rev 4, pkg 9, 9 cores) |
| clk_ctl_st [0x1e0] | 0x3048000a | cc_caps (bit 28 = PMU present) |
| pmucontrol [0x600] | 0x00010000 | clk_ctl_st (bit 16 = ALP available) |
| pmucaps [0x604] | 0x01770180 | pmucontrol (ILP div 0x177, ALP_REQ_EN and HT_REQ_EN) |
| ... | ... | each line shows the register above it |

The self-test fits too. Step 1 "read 4 B @0" returned 0x00000001, which was the previous register value. Step 2
wrote 4 B of zeros and read back `e0 62 27 2a`: that is RAM word 0 from step 1's read, not what step 2 wrote.
The writes may well be fine. The "all cores up 0" and odd tmlow/tmhigh values are the same lag, made worse by
my dump passing four reads as printk arguments (C leaves their evaluation order open).

**Where it starts:** the only data error in the log is `DATA_CRC` on request #244, a 4-byte CMD53 read of
F1 0x080ac = **chipcommon 0x0ac = `capabilities_ext`**. `brcmf_chip_setup()` reads it unconditionally. That
register only exists from chipcommon rev 35 (bcma reads it only then), and this 4329's chipcommon is **rev 29**.
dhd never reads it. Everything read before it was correct: `ramsize 0x60000` = dhd's 393216. After the CRC,
sdhci reset the CMD and DATA lines, but the A4 controller kept one word in its buffer. From then on each read
returns the word before it. That also explains the original `-110` on the first RAM write, and
probably the garbage chip ids on a module reload.

### What round 2 changes (all built, not run)
1. **Fix (chip.c):** read `capabilities_ext` only when chipcommon rev >= 35, as bcma does. Otherwise 0. That
   removes the read that caused the CRC.
2. **sdhci-t4 `fifo_guard=1` (default):** after any data error, and before any request whose PRESENT_STATE says
   read data is available, it waits up to 20 ms for the data lines, drains every word the buffer reports,
   and resets DATA if still busy. It logs `sdhci-t4 guard: prnsts A -> B, drained N word(s) ...`.
3. **Read-lag detector + repair (brcmfmac `t4_lag_fix=1`):** `t4dl <tag>: window regs read back ...` reads
   SBADDRLOW/MID/HIGH back with CMD52 and compares them with the cached window. Then `fresh window ... ->
   chipid X again Y caps Z cc idhigh W -> reads OK / READS WRONG` forces a new window write and reads chipid
   twice, caps and chipcommon sbidhigh (healthy: 0x....4329 twice, idhigh core 0x800). This runs before
   chip_attach, after chip_attach and in every diag dump. If it sees the one-word lag pattern, it pops one
   word straight from the SDHCI buffer (sdhci-t4 `t4_sdhci_fifo_pop`, found with symbol_get, so the load
   order is unchanged). Then it rechecks, at most twice, and logs `after fifo pop: reads FIXED / still wrong`.
4. **Core dump fixed:** one read per statement, plus sbidhigh (the core id lets you check that the read went to
   the right core). State is printed as `UP (clock, no reset/reject)` / `IN RESET` / `down` from
   tmstatelow alone, the SB rule (CLOCK set, RESET and REJECT clear).
5. Unchanged from round 1: the dhd sequence at download (`t4_dl_passive=1`: ARM disable + SOCRAM reset after
   ALP is up; no D11 reset; CC_BPRESEN instead of CARDCTRL/RES_RELOAD), self-test with automatic size
   fallback, full read-back verify, the sdhci-t4 error decoder and CMD53 trace.

Modules (`wifi/mainline/modules/`): `brcmfmac.ko` md5 1ff16a3e19f2ba1f16e55b34fcdc75cb, `sdhci-t4.ko`
md5 cf8cc2444e5f3677928b2f5d36c1a70c. Previous versions: `*.ko.prev` = round 1, `*.ko.orig` = before my
changes. cfg80211/brcmutil/brcmfmac-wcc are unchanged. Diff: `kernel-wifi2-debug.patch`.

### Next fresh boot: run exactly this
```
cd <the development tree>
adb shell mkdir -p /data/local/tmp/wifi
adb push wifi/mainline/modules/cfg80211.ko wifi/mainline/modules/brcmutil.ko wifi/mainline/modules/brcmfmac.ko \
         wifi/mainline/modules/brcmfmac-wcc.ko wifi/mainline/modules/sdhci-t4.ko \
         wifi/mainline/android/t4-wifi-load.sh /data/local/tmp/wifi/
adb shell '/t4ram/busybox dmesg -c >/dev/null; /t4ram/busybox sh /data/local/tmp/wifi/t4-wifi-load.sh; /t4ram/busybox dmesg > /data/local/tmp/wifi/dl2.txt'
adb pull /data/local/tmp/wifi/dl2.txt wifi/mainline/dl2.txt
grep -E 't4dl|sdhci-t4|brcmf|mmc0' wifi/mainline/dl2.txt
```
Expected if the fix is right:
- no `sdhci-t4 ERROR irq ... DATA_CRC` during attach (there was one at request #244 before)
- `t4dl pre-chip-attach` / `post-chip-attach` / `attach` / `dl-alp` / `dl-passive`: `-> reads OK`, chipid
  `0x09944329`, idhigh core 0x800, window read back == cached
- core dump: SOCRAM 0x80e `UP`, ARM 0x82a `IN RESET`
- `t4dl selftest 1..8` all pass -> `firmware written OK` -> `verify: 271938 of 271938 bytes checked,
  0 mismatches` -> `nvram written OK, starting ARM`. Any later failure (F2 / firmware iovars) is a new stage.

If not:
- `READS WRONG` already at `pre-chip-attach`: the lag exists before brcmfmac reads anything, so something
  during enumeration left a word. Look for `sdhci-t4 guard:` and ERROR lines before it.
- `ONE-WORD READ LAG` then `after fifo pop: reads FIXED`: the repair works. Look for which ERROR line came first.
  The download should then go through.
- `after fifo pop: still wrong`: send dl2.txt (the `guard`/`fifo pop` lines show the PRESENT_STATE and popped
  words).

Variant for a second fresh boot only if needed: `T4_SDHCI_PARAMS="fifo_guard=0"` (no guard, so only fix 1
is tested), or `T4_BRCMF_PARAMS="t4_lag_fix=0"`.

---

# Round 1 notes (before dl1; the chip-side theory below is superseded by Round 2)

Status: **built, not run.** Done offline only; nothing touched the phone.
This build is a **candidate fix plus a decisive instrumented build**. It runs the download prep the way
the working dhd driver did. Then a RAM self-test picks a CMD53 mode that works, or proves the RAM is not
writable, before the 271938-byte download starts. Every step is logged.

## 1. What the failure tells us (findings)

- **The -16 after the failure is the key clue.** `brcmf_sdio_htclk: Failed access turning clock off: -16`
  is -EBUSY. In 7.3 the only source of -EBUSY on a CMD52 is the mmc core's SDIO busy pre-wait
  (`drivers/mmc/core/core.c:233-244`). Before every CMD52/CMD53 (except CCCR ABORT/SUSPEND) it polls
  `sdhci_card_busy()` (PRESENT_STATE DAT0) for 500 ms. So after the failed write, **the card held DAT0 low,
  i.e. it was still busy with the write.** The 3.0 kernel has no such pre-wait.
- That makes `-110` a **data timeout after the data block was sent**. The card took the 64-byte block and
  then never finished it (busy). The SDHCI hardware timeout is 0xE (SDHCI_QUIRK_BROKEN_TIMEOUT_VAL) =
  2^27 / 48 MHz TMCLK, about 2.8 s per CMD53. A host-side data error looks different: a host PIO or byte-count
  bug gives DATA_CRC (-84) or a card waiting for more data with DAT0 high, not a busy card. **The SDIO core
  inside the chip could not complete the backplane write to SOCRAM.** Register reads and 4-byte writes to
  chipcommon worked (chip id, core revs, the error-checked pmucontrol write in probe_attach).
- **The host and mmc core do the same transfer as on 3.0.** Compared line by line:
  - mmc core: `sdio_io_rw_ext_helper` is unchanged. A 2048 B `sdio_memcpy_toio` on F1 with
    `max_blk_count = 1` (NO_MULTIBLOCK) and `cur_blksize = 64` becomes **32 block-mode CMD53s of 1 block x 64 B**
    on both kernels. dhd went through the same call (`bcmsdh_sdmmc.c sdioh_request_packet -> sdio_memcpy_toio`).
    iDroid's a4-sdio.c comment ("~4k single-block CMD53") confirms 271938 / 64.
  - sdhci 7.3 vs 3.0, PIO write: transfer mode = BLK_CNT_EN, single block, write in both. Block size reg =
    MAKE_BLKSZ(7, 64), block count 1. Timeout = 0xE in both (BROKEN_TIMEOUT_VAL returns max_timeout_count).
    The SPACE_AVAIL -> `sdhci_write_block_pio` loop is the same. Clock: SPEC_300 even divider 48/2 = 24 MHz in
    both. 4-bit bus, no HISPD.
  - brcmfmac's address: window from the 3 SBADDR CMD52s, offset | SBSDIO_SB_ACCESS_2_4B_FLAG, incrementing.
    This is what dhd's `bcmsdh_rwdata` does.
- **What differs: the chip prep.** brcmfmac does more than dhd before the first RAM write:

  | step | dhd 4.218 (works) | brcmfmac 7.3 (fails) |
  |---|---|---|
  | attach | CHIPCLKCSR ALP req, force ALP, pull-ups off, si_attach (scan only, *no PMU init*), `corecontrol \|= CC_BPRESEN` | same clock steps, then **set_passive at attach**: ARM CM3 disable, **802.11 core reset (FGC+CLOCK, out of reset)**, SOCRAM reset. **CCCR 0xF1 WLANRESET** (a vendor CCCR the 4.218 driver never uses), **pmucontrol \|= RES_RELOAD (bit 14, undefined on this PMU)** |
  | end of probe | CHIPCLKCSR = 0 (drop clock) | CHIPCLKCSR = 0 |
  | download | clkctl(AVAIL) with alp_only -> **then** ARM disable + SOCRAM reset (dhdsdio_download_state) -> 4 B zero at ramsize-4 -> 2 KB writes | clkctl(AVAIL) with alp_only -> 32 KB (now 2 KB) writes straight away. The SOCRAM was reset *before* the clock drop, not after ALP came back |
- **Why a reload gives garbage chip ids:** the backplane, or at least the SDIO core's backplane master, is
  wedged mid-write. CMD52 to F0 still answers, but backplane reads return junk or time out. Only a real chip
  reset clears it. Recovery attempt: section 5.
- **The ~5.3 s:** the 2.8 s hardware data timeout above, plus the firmware request (the board-specific
  name is tried first) and the clock request. The new log prints µs timings, so the next run shows the split.

## 2. Likely root causes, ranked

1. **SOCRAM not accepting writes because of brcmfmac's prep order and extra steps** (chip-side backplane
   stall). Inside this:
   - a. the SOCRAM reset was done at attach, before the clock drop. dhd does it right before the download,
     with ALP up.
   - b. brcmfmac's extra 802.11-core reset. On an SB chip the prereset/PHY bits are ignored, so D11 comes out
     of reset with its clock on and no PHY clock. D11 is a backplane initiator. dhd never touches it.
   - c. the CARDCTRL / RES_RELOAD writes (less likely, but dhd never does them).
2. **Block-mode CMD53 writes broken on this host+card while byte mode works.** Unlikely, because dhd used the
   same one-block mode, but the self-test checks it and falls back to byte mode on its own.
3. **Size-dependent PIO write problem** (anything over 4 B). Even less likely. The self-test checks it and falls back.
4. Host-side 7.3 regression in sdhci: no difference found (see above). The new sdhci-t4 trace confirms or rules
   it out: IRQ sequence, PRESENT_STATE and DAT levels for every big CMD53.

## 3. What I changed (backups `*.pre-wifi2`; full diff `wifi/mainline/kernel-wifi2-debug.patch`)

All in `src/linux-7.3`, built in `src/kbuild-73-wifi` (HZ=100, non-debug, same vermagic
`7.3.6 SMP preempt mod_unload ARMv7 p2v8`). No DTS, no core sdhci.c, no zImage.

**brcmfmac** (`chip.c`, `chip.h`, `sdio.c`, `sdio.h`, `bcmsdh.c`). All new behaviour applies only when chip == 4329:
- `chip.c`: `cm3_set_passive` skips the 802.11-core reset for the 4329 (param **`t4_d11_reset=0`**, 1 = upstream).
  New `brcmf_chip_t4_dump()` logs every core's SB tmstatelow/tmstatehigh/imstate/idlow and up/down state.
- `sdio.c` probe_attach: skips the CARDCTRL and RES_RELOAD writes and sets SDIO `corecontrol |= CC_BPRESEN` as
  dhd does (**`t4_upstream_attach=0`**, 1 = upstream). This also lets a CCCR RES reset the backplane (recovery).
- `sdio.c` download_firmware, after clkctl(AVAIL):
  - full diag dump (`t4dl dl-alp:`): CHIPCLKCSR, CCCR IOEN/IORDY, **F1 FBR block size read back from the card**,
    chipcommon chipid/caps/clk_ctl_st/pmucontrol/pmustatus/res_state/res_pending/min_res/max_res, SOCRAM
    coreinfo, SDIO corecontrol/corestatus/intstatus, the SB state of every core
  - **`t4_dl_passive=1`**: ARM disable + SOCRAM reset again here (dhd order), then another dump (`dl-passive`)
  - **`t4_dl_selftest=1`**: RAM self-test (bcmsdh.c `brcmf_sdiod_t4_selftest`), each step written, read back
    and compared, with µs timing:
    1 read 4 B @0 · 2 write 4 B zero @ramsize-4 (dhd) · 3 write 4 B @0 · 4 8 B · 5 16 B · 6 32 B ·
    7 64 B (byte mode) · 8 128 B (**block mode** = the download's mode).
    On the first failure it sends a CCCR ABORT for F1 and pings the card with a CMD52 (ANSWERS/HUNG).
    If the card answers, the download uses the largest size that passed (e.g. 64 B byte mode when only block
    mode fails). If it is hung or not even 4 B works, there is no download and a final dump is taken.
  - `t4_dl_force_alp=1` (optional): write FORCE_HW_CLKREQ_OFF|FORCE_ALP before the download.
  - **`t4_dl_verify=1`**: reads the whole image back after the download and counts mismatches (like the iDroid
    "A4 verify"). On failure: F1 abort + `dl-fail` dump. On success: `t4dl: firmware written OK`, then
    `nvram written OK, starting ARM` + `pre-active` dump.
- `bcmsdh.c`: `ramrw_chunk` (yours, default 2048) is kept. The error line now also names the mode (block/byte).

**sdhci-t4.c**
- `.irq` hook: **any SDHCI error interrupt** is logged decoded (CMD_TIMEOUT / DATA_TIMEOUT / CRC...) with the time
  since the request, PRESENT_STATE decoded (DAT[3:0] levels, write/read active, inhibit bits, buffer flags),
  cmd/arg/xfer mode/blksz/blkcnt/resp/hostctl/clock/timeout/IER, the **last 16 requests** (decoded CMD52/CMD53),
  and a full `sdhci_dumpregs` (first `err_dumps=4`).
- request wrapper: logs the next **`trace=48`** CMD53s longer than 4 bytes (so the self-test and the first
  download blocks, not the attach register reads). With **`trace_irq=1`** it also logs each IRQ status of those
  requests with µs timing.
- `reset_ms=12`: length of the GPIO6 reset pulse (use 500 for retries in the same boot).
- `exit_cccr_reset=1`: on rmmod, sends CMD52 CCCR ABORT(F1) then ABORT.RES (with CC_BPRESEN set this resets
  the backplane too), then the usual GPIO reset hold.
- `android/t4-wifi-load.sh`: now also passes `${T4_BRCMF_PARAMS}` to brcmfmac, as it already did
  `${T4_SDHCI_PARAMS}` for sdhci-t4 (backup `.pre-wifi2`).

**Built modules** (`wifi/mainline/modules/`, stripped; previous builds kept as `*.ko.prev`):

| module | md5 | note |
|---|---|---|
| brcmfmac.ko | 3a25ac39fc9637636cdae58d6011dec8 | new |
| sdhci-t4.ko | 06ce1ffce3414754e49256f614c5079e | new |
| cfg80211.ko, brcmutil.ko, brcmfmac-wcc.ko | unchanged | |

Same kernel requirement as before: the non-debug **kbuild-73-fast** zImage.

## 4. Test procedure (one fresh boot)

Fresh boot into KitKat on kbuild-73-fast. Nothing Wi-Fi loaded yet (`adb shell cat /proc/modules` shows
no brcmfmac/sdhci_t4). Make sure nothing uses pmutool/I2C0 while sdhci-t4 loads (as before).

```
cd <the development tree>
adb shell mkdir -p /data/local/tmp/wifi
adb push wifi/mainline/modules/cfg80211.ko wifi/mainline/modules/brcmutil.ko wifi/mainline/modules/brcmfmac.ko \
         wifi/mainline/modules/brcmfmac-wcc.ko wifi/mainline/modules/sdhci-t4.ko \
         wifi/mainline/android/t4-wifi-load.sh /data/local/tmp/wifi/
adb shell '/t4ram/busybox dmesg -c >/dev/null; /t4ram/busybox sh /data/local/tmp/wifi/t4-wifi-load.sh; /t4ram/busybox dmesg > /data/local/tmp/wifi/dl1.txt'
adb pull /data/local/tmp/wifi/dl1.txt wifi/mainline/logs/dl1.txt
grep -E 't4dl|sdhci-t4|brcmf|mmc0' wifi/mainline/logs/dl1.txt
```
(The script waits up to 30 s for wlan0. Defaults are the dhd sequence; no extra parameters needed.)

**What to look for**, in order:
1. `t4dl attach:` lines: chipid 0x...4329 sane, `sdio corecontrol ... |= CC_BPRESEN (err 0)`, SOCRAM `up 1`.
2. `t4dl dl-alp:` `chipclkcsr` should have bit 0x40 (ALP_AVAIL). Also check `F1 FBR blksz 64 (cur 64)`.
   SOCRAM (core 0x80e) `tmlow` should be `00010000` (clock on, no reset/reject); ARM (0x82a) `tmlow` has the reset
   bit (0x1) set, normally `00000003`; D11 (0x812) is now left alone.
3. `t4dl selftest 1..8` lines:
   - **all 8 pass**, then `firmware written OK`, `verify: 271938 of 271938 bytes checked, 0 mismatches`,
     `nvram written OK, starting ARM` -> **cause 1 fixed** (dhd ordering / no D11 reset / no CARDCTRL-RES_RELOAD).
     If F2/firmware start then fails, that is a later stage: send the log.
   - **only step 8 fails, card ANSWERS** -> block-mode writes are broken (cause 2). The download continues on its
     own in 64 B byte mode; check `verify ... 0 mismatches`.
   - **step 4..7 fails, card ANSWERS** -> size-dependent (cause 3). The download continues in the largest
     good size.
   - **step 1, 2 or 3 fails** (or the card is HUNG) -> the SOCRAM is not writable even with the dhd sequence.
     Send the `dl-alp`/`dl-passive`/`selftest-fail` dumps and the `sdhci-t4 ERROR` block. These show whether it
     is a DATA_TIMEOUT with DAT0=0 (card busy, chip-side) or a CMD_TIMEOUT / CRC.
4. Any `sdhci-t4 ERROR irq ...` block: the decoded error, `DAT[3:0]` (0xe = DAT0 low = card busy), and the
   history of the last 16 commands.

**Send back:** `wifi/mainline/logs/dl1.txt` (the whole dmesg).

## 5. Fallbacks in the same boot (parameters)

After a failure, first check whether the chip is still usable without a reboot. That is valuable in itself.
Reset and re-enumerate (brcmfmac stays loaded and re-probes the new card):
```
adb shell '/t4ram/busybox dmesg -c >/dev/null; rmmod sdhci_t4; sleep 1; insmod /data/local/tmp/wifi/sdhci-t4.ko reset_ms=500; sleep 25; /t4ram/busybox dmesg > /data/local/tmp/wifi/dl2.txt'
adb pull /data/local/tmp/wifi/dl2.txt wifi/mainline/logs/dl2.txt
```
rmmod sends CCCR ABORT + RES (backplane reset through CC_BPRESEN) and holds GPIO6 low until the insmod, which
pulses it for another 500 ms. In dl2.txt, check `t4dl attach:`: if the chipid reads 0x...4329 and the core
SB states look like dl1's, the retry is meaningful, and so is the **chip reset sequence** (please report it).
If the chip id is garbage, the chip needs a reboot and only the first attempt per boot counts.

If the retry is meaningful, try these in order. brcmfmac parameters are writable at runtime: set them
before the `insmod sdhci-t4.ko`, one variant per rmmod/insmod cycle:

| variant | commands (before `insmod sdhci-t4.ko reset_ms=500`) | tests |
|---|---|---|
| B | `echo 1 > /sys/module/brcmfmac/parameters/t4_dl_force_alp` | ALP forced on through the download |
| C | add `max_hz=12000000` to the sdhci-t4 insmod | signal integrity / timing at 24 MHz |
| D | `echo 64 > /sys/module/brcmfmac/parameters/ramrw_chunk` (byte mode from the start) | skip block mode entirely |
| E | `echo 1 > .../t4_d11_reset; echo 1 > .../t4_upstream_attach; echo 0 > .../t4_dl_passive` | upstream sequence (bisect, if A worked) |

For a fresh-boot variant, put the brcmfmac ones in `T4_BRCMF_PARAMS` and the sdhci ones in `T4_SDHCI_PARAMS`, e.g.
`adb shell 'T4_BRCMF_PARAMS="t4_dl_force_alp=1" T4_SDHCI_PARAMS="max_hz=12000000" /t4ram/busybox sh /data/local/tmp/wifi/t4-wifi-load.sh'`.
To silence the trace later: `trace=0` (sdhci-t4) and `t4_dl_selftest=0 t4_dl_verify=0` (brcmfmac).
Rescue is unchanged: `echo 1 > /sys/module/sdhci_t4/parameters/hold_reset`.

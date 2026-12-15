#!/usr/bin/env python3
"""Patch the iPhone 4 (n92ap) iBEC to boot Linux from iOS's System partition by itself.

    patch-ibec-upgrade-n92.py [--stop STAGE] IBEC_SIGPATCHED OUT

IBEC_SIGPATCHED: iOS 6.1.3 (10B329) iBEC.n92ap.RELEASE.dfu, decrypted (img3 payload,
iBoot-1537.9.55, base 0x5ff00000) and run through iBoot32Patcher (signature checks off).
OUT: the raw image kloader starts from iOS.  The n92 counterpart of SlateOS's
devices/a5/scripts/patch-ibec-upgrade.py (iBoot-2261, A5); every address here was found
in this image by disassembly -- README.md lists how.

iBEC's boot command "upgrade" (handler 0x5ff012e8) mounts nand0<'a'+boot-partition>,
loads /boot/apticket.der, /boot/applelogo, /boot/devicetree (dtre), /boot/ramdisk (rdsk),
/boot/kernelcache (krnl, complzss Mach-O) and jumps to the Mach-O entry.  Patches:

  autoboot     0x5ff00ce8  bne 0x5ff00d8c (auto-boot != true) -> nop
  command      0x5ff00e6c  the dispatcher's "boot-command" literal -> "upgrade" (0x5ff34565)
    getenv     0x5ff00d4c  bl getenv -> nop (r0 is then the string itself)
  partition    0x5ff0137c  upgrade's boot-partition value "2" (nand0c) -> "0" (0x5ff34831,
                           nand0a = System, what fsboot uses: platform defaults 0x5ff1e7ec)
  no-saveenv   0x5ff012f8  bl nvram_save (0x5ff1aa18) after setenv auto-boot=false -> nop:
                           nothing in this path writes NVRAM
  direct-jump  0x5ff008b4  the jump helper (0x5ff22fcc(0); prepare_and_jump(3, ...)) becomes
                           cpsid if; mov r4,r0; bl 0x5ff1f2d0 (CPU quiesce: clean D-cache,
                           MMU + caches off -- Linux needs the MMU off); blx r4; b .
                           prepare_and_jump's platform quiesce calls are skipped: on the 4S
                           they powered the display down before Linux.

A failed load returns -1 to the dispatcher (iBoot-1537 records nothing, does not reboot):
the phone stays in iBEC recovery; Power+Home restarts it into iOS (NVRAM untouched).

--stop STAGE (bring-up): return to the dispatcher right after STAGE succeeded
(mount | devicetree | ramdisk | kernelcache) -> Recovery screen = reached.
"""
from __future__ import annotations

import struct
import sys
from pathlib import Path

BASE = 0x5FF00000
NOP16 = b"\x00\xbf"
NOP32 = NOP16 * 2

STR_UPGRADE = 0x5FF34565          # "upgrade"
STR_BOOT_COMMAND = 0x5FF345A6     # "boot-command"
STR_TWO = 0x5FF348BE              # "2"
STR_ZERO = 0x5FF34831             # "0"
BOOT_TABLE = 0x5FF42040           # {"upgrade", handler|1}
UPGRADE_HANDLER = 0x5FF012E8

SITE_AUTOBOOT = 0x5FF00CE8
LIT_CMD = 0x5FF00E6C
SITE_CMD_LDR = 0x5FF00D4A
SITE_CMD_GETENV = 0x5FF00D4C
GETENV = 0x5FF16438
LIT_PART = 0x5FF0137C
SITE_SAVEENV = 0x5FF012F8
NVRAM_SAVE = 0x5FF1AA18
JUMP_HELPER = 0x5FF008B4
JUMP_HELPER_ORIG = bytes.fromhex("b0b502af054600200c4622f085fb")   # push; add r7,sp,#8; mov r5,r0; movs r0,#0; mov r4,r1; bl 0x5ff22fcc
CPU_QUIESCE = 0x5FF1F2D0

# (address, original 16-bit instruction) reached only once STAGE succeeded; replaced by
# "add sp,#4; pop {r7,pc}" = the handler's own epilogue (returns 0 = not a failure? no:
# r0 holds the stage's result 0 -> dispatcher sees success and drops to recovery)
STOPS = {
    "mount": (0x5FF01310, 0x481C),        # ldr r0, =/boot/apticket.der
    "devicetree": (0x5FF01338, 0x4816),   # ldr r0, =/boot/ramdisk
    "ramdisk": (0x5FF01344, 0x4815),      # ldr r0, =/boot/kernelcache
    "kernelcache": (0x5FF01362, 0x4910),  # ldr r1, =boot args (before the jump)
}
EPILOGUE = b"\x01\xb0\x80\xbd"            # add sp, #4; pop {r7, pc}


def off(va: int) -> int:
    return va - BASE


def thumb_bl(at: int, target: int) -> bytes:
    d = target - (at + 4)
    s = (d >> 24) & 1
    i1, i2 = (d >> 23) & 1, (d >> 22) & 1
    j1, j2 = (~(i1 ^ s)) & 1, (~(i2 ^ s)) & 1
    return struct.pack("<HH", 0xF000 | (s << 10) | ((d >> 12) & 0x3FF),
                       0xD000 | (j1 << 13) | (j2 << 11) | ((d >> 1) & 0x7FF))


def thumb_bw(at: int, target: int) -> bytes:
    h1, h2 = struct.unpack("<HH", thumb_bl(at, target))
    return struct.pack("<HH", h1, (h2 & ~0x5000) | 0x1000)


# Panel power (the 4S "panel-cave", 2026-12-06): after iOS slept the display under kloader the
# PMU's LDO enables are off; iBEC's pinot_init (0x5FF0B0BC) only pulses reset GPIO 0x206 and
# fails -> dark.  The main task's first platform_init_display call goes through a cave that writes
# the LDO enable registers (A4 PMU 0x14/0x15/0x16/0x18, openiBoot plat-a4/pmu.c) back to the values
# of a working display, waits 10 ms, then continues into platform_init_display.
PMU_WRITE = 0x5FF09E5C            # pmu_write(bus 0, reg, val, verify): i2c 0xE8, verify reads 0xE9
UDELAY = 0x5FF1E0B8               # (u64 us in r0:r1)  pinot_init: 7000 / 25000
INIT_DISPLAY = 0x5FF1C6D4         # platform_init_display (calls display_init 0x5FF021E4)
LOGO_CALL = 0x5FF01328            # upgrade handler: bl load_image(/boot/applelogo, 'logo')
LOAD_LOGO = 0x5FF1B2B4
FAIL_PRINTF = 0x5FF01350          # upgrade handler: every failed stage -> bl printf(msg) here
PRINTF = 0x5FF32E14
SETENV = 0x5FF16608               # setenv(name, value, flags)
NVRAM_SAVE_FN = 0x5FF1AA18
CAVE2 = 0x5FF01030                # after the panel cave, still inside setpicture (ends 0x5FF01060)
FAIL_PATH = 0x5FF0135A            # upgrade handler, shared failure: mov.w r0,#-1 (after printf)
REBOOT_CMD = 0x5FF00FBC           # "reboot" console handler: display off + platform reset (no args)
PANEL_CALL = 0x5FF00BDE           # main task: bl platform_init_display
CAVE = 0x5FF00FCC                 # bgcolor (40 B) + setpicture (108 B) console handlers, contiguous
CAVE_SIZE = 0x5FF01060 - CAVE


I2C_XFER = 0x5FF09CC8            # (bus, addr, txbuf, txlen, [rxbuf, rxlen, 1]) -> 0 ok; pmu_write's verify read


def panel_cave(regs: list[tuple[int, int]]) -> bytes:
    """Only ever turns rails ON: for each {reg, bits} read the register (i2c 0xE9), OR the bits,
    write it back; registers r0-r7 + lr preserved, then on into platform_init_display.  Lives in
    the bgcolor/setpicture console command handlers (only reachable by typing those commands):
    the zeros at the end of the image are data iBEC uses (the cave there rebooted it, 2026-12-06)."""
    c = CAVE
    code = bytearray(b"\x2d\xe9\xff\x40\x85\xb0")                  # push.w {r0-r7,lr}; sub sp,#20
    adr_at = len(code)
    code += b"\x00\xa4" + bytes([len(regs), 0x25])                    # adr r4,table (fixed below); movs r5,#n
    loop = len(code)
    code += b"\x20\x78" + b"\x8d\xf8\x0c\x00"                       # ldrb r0,[r4]; strb.w r0,[sp,#12]
    code += b"\x0d\xf1\x0d\x00\x00\x90"                             # add.w r0,sp,#13; str r0,[sp]
    code += b"\x01\x20\x01\x90\x02\x90"                             # movs r0,#1; str [sp,#4]; str [sp,#8]
    code += b"\x00\x20\xe9\x21\x0d\xf1\x0c\x02\x01\x23"             # r0=0 r1=0xe9 r2=sp+12 r3=1
    code += thumb_bl(c + len(code), I2C_XFER)
    code += b"\x9d\xf8\x0d\x20\x61\x78\x0a\x43"                     # ldrb.w r2,[sp,#13]; ldrb r1,[r4,#1]; orrs r2,r1
    code += b"\x00\x20\x21\x78\x00\x23"                             # r0=0; ldrb r1,[r4]; r3=0
    code += thumb_bl(c + len(code), PMU_WRITE)
    code += b"\x02\x34\x01\x3d"                                     # adds r4,#2; subs r5,#1
    d = (loop - (len(code) + 4)) >> 1
    code += struct.pack("<H", 0xD100 | (d & 0xFF))                     # bne loop
    code += b"\x42\xf2\x10\x70\x00\x21"                             # movw r0,#0x2710 (10 ms); movs r1,#0
    code += thumb_bl(c + len(code), UDELAY)
    code += b"\x05\xb0\xbd\xe8\xff\x40"                             # add sp,#20; pop.w {r0-r7,lr}
    code += thumb_bw(c + len(code), INIT_DISPLAY)                    # b.w platform_init_display
    while (c + len(code)) % 4:
        code += b"\x00\xbf"                                          # nop
    table_off = len(code)
    for reg, bits in regs:
        code += bytes([reg, bits])
    imm = (c + table_off - ((c + adr_at + 4) & ~3)) >> 2
    code[adr_at:adr_at + 2] = struct.pack("<H", 0xA400 | imm)          # adr r4, table
    if len(code) > CAVE_SIZE:
        raise SystemExit(f"panel cave {len(code)} bytes > {CAVE_SIZE}")
    return bytes(code)


def cstr(img: bytes, va: int) -> bytes:
    o = off(va)
    return img[o:img.index(b"\0", o)]


def ldr_lit_refs(img: bytes, lit_va: int) -> list[int]:
    refs = []
    for o in range(0, len(img) - 4, 2):
        hw = struct.unpack_from("<H", img, o)[0]
        pc = (BASE + o + 4) & ~3
        if hw >> 11 == 0b01001 and pc + (hw & 0xFF) * 4 == lit_va:
            refs.append(BASE + o)
        elif hw == 0xF8DF and pc + (struct.unpack_from("<H", img, o + 2)[0] & 0xFFF) == lit_va:
            refs.append(BASE + o)
    return refs


def site(img: bytearray, name: str, va: int, orig: bytes, new: bytes) -> str:
    cur = bytes(img[off(va):off(va) + len(orig)])
    if cur == new:
        return f"{name:<12} {va:#x}: already patched"
    if cur != orig:
        raise SystemExit(f"{name}: unexpected bytes at {va:#x}: {cur.hex()} (want {orig.hex()})")
    img[off(va):off(va) + len(new)] = new
    return f"{name:<12} {va:#x}: {orig.hex()} -> {new.hex()}"


def patch(img: bytearray, stop: str | None = None, panel: list[tuple[int, int]] | None = None,
          fail_reboot: bool = False, fail_log: bool = False, late: bool = False) -> list[str]:
    # input must be iBEC.sigpatched (iBoot32Patcher): the raw iBEC.dec rejects every img3
    # ("failed to load devicetree", 2026-12-07 -- cost a morning)
    if img[0x18B58:0x18B5C] != bytes.fromhex("00201860") or img[0x19522:0x19526] != bytes.fromhex("01200120"):
        raise SystemExit("input is not signature-patched: use iBEC.sigpatched, not ipsw/iBEC.dec")
    if img[0x200:0x20F] != b"iBEC for n92ap," or not img[0x280:0x290].startswith(b"iBoot-1537.9.55"):
        raise SystemExit("not the iOS 6.1.3 n92ap iBEC (iBoot-1537.9.55)")
    for va, want in [(STR_UPGRADE, b"upgrade"), (STR_BOOT_COMMAND, b"boot-command"),
                     (STR_TWO, b"2"), (STR_ZERO, b"0")]:
        if cstr(img, va) != want:
            raise SystemExit(f"string at {va:#x} is {cstr(img, va)!r}, not {want!r}")
    if struct.unpack_from("<II", img, off(BOOT_TABLE)) != (STR_UPGRADE, UPGRADE_HANDLER | 1):
        raise SystemExit("boot-command table moved")
    for lit, only in [(LIT_CMD, [SITE_CMD_LDR]), (LIT_PART, [0x5FF01300, 0x5FF01354])]:
        refs = ldr_lit_refs(img, lit)
        if refs != only:
            raise SystemExit(f"literal {lit:#x} loaded from {[hex(r) for r in refs]}, expected {[hex(r) for r in only]}")
    if panel and late:
        # --panel-late: rails on + platform_init_display only once every image is loaded (early
        # display init made the /devicetree load fail, 2026-12-07); r4 survives the call
        jump = (b"\x04\x46"                               # mov r4, r0  (entry)
                + thumb_bl(JUMP_HELPER + 2, CAVE)         # rails on, platform_init_display
                + b"\x73\xb6"                               # cpsid if
                + thumb_bl(JUMP_HELPER + 8, CPU_QUIESCE)
                + b"\xa0\x47" + b"\xfe\xe7")
    else:
      jump = (b"\x73\xb6"                                   # cpsid if
            + b"\x04\x46"                                 # mov r4, r0  (entry)
            + thumb_bl(JUMP_HELPER + 4, CPU_QUIESCE)      # clean D-cache, MMU + caches off
            + b"\xa0\x47"                                 # blx r4
            + b"\xfe\xe7")                                # b .
    jump += JUMP_HELPER_ORIG[len(jump):]
    orig_jump = JUMP_HELPER_ORIG + bytes(img[off(JUMP_HELPER) + len(JUMP_HELPER_ORIG):off(JUMP_HELPER) + len(jump)])
    out = [
        site(img, "autoboot", SITE_AUTOBOOT, b"\x50\xd1", NOP16),
        site(img, "command", LIT_CMD, struct.pack("<I", STR_BOOT_COMMAND), struct.pack("<I", STR_UPGRADE)),
        site(img, "  getenv", SITE_CMD_GETENV, thumb_bl(SITE_CMD_GETENV, GETENV), NOP32),
        site(img, "partition", LIT_PART, struct.pack("<I", STR_TWO), struct.pack("<I", STR_ZERO)),
        site(img, "no-saveenv", SITE_SAVEENV, thumb_bl(SITE_SAVEENV, NVRAM_SAVE), NOP32),
        site(img, "direct-jump", JUMP_HELPER, orig_jump, jump),
    ]
    if fail_reboot or fail_log:   # diagnostics: the failure message is also saved as NVRAM "t4fail" (read in iOS: nvram t4fail)
        c = CAVE2
        code = bytearray(b"\x10\xb5\x04\x46")                        # push {r4,lr}; mov r4,r0 (msg)
        adr_at = len(code)
        code += b"\x00\xa0\x21\x46\x00\x22"                           # adr r0,name; mov r1,r4; movs r2,#0
        code += thumb_bl(c + len(code), SETENV)
        code += thumb_bl(c + len(code), NVRAM_SAVE_FN)
        code += b"\x20\x46\xbd\xe8\x10\x40"                           # mov r0,r4; pop.w {r4,lr}
        code += thumb_bw(c + len(code), PRINTF)                        # b.w printf(msg)
        while (c + len(code)) % 4:
            code += b"\x00\xbf"
        name_off = len(code)
        code += b"t4fail\0\0"
        code[adr_at:adr_at + 2] = struct.pack("<H", 0xA000 | ((c + name_off - ((c + adr_at + 4) & ~3)) >> 2))
        assert c + len(code) <= 0x5FF01060
        out.append(site(img, "fail-nvram", c, bytes(img[off(c):off(c) + len(code)]), bytes(code)))
        out.append(site(img, "fail-print", FAIL_PRINTF, thumb_bl(FAIL_PRINTF, PRINTF), thumb_bl(FAIL_PRINTF, c)))
    if fail_reboot:   # a failed load stage reboots (-> iOS) instead of returning to recovery
        out.append(site(img, "fail-reboot", FAIL_PATH, b"\x4f\xf0\xff\x30", thumb_bl(FAIL_PATH, REBOOT_CMD)))
    if panel:
        # with the display alive iBEC draws /applelogo, and the next image load (/devicetree) then
        # fails ("failed to load devicetree", 2026-12-07); the cave already initialises the display,
        # the logo stage's result was never checked: skip it
        code = panel_cave(panel)
        out.append(site(img, "panel-cave", CAVE, bytes(img[off(CAVE):off(CAVE) + len(code)]), code))
        if not late:
            out.append(site(img, "panel-call", PANEL_CALL, thumb_bl(PANEL_CALL, INIT_DISPLAY), thumb_bl(PANEL_CALL, CAVE)))
    if stop:
        va, orig = STOPS[stop]
        # return 0 from the handler: movs r0,#0 is not needed -- each stage's result is in
        # r0 and was just tested == 0 (cbz) before reaching va
        out.append(site(img, f"stop:{stop}"[:12], va, struct.pack("<H", orig) + img[off(va) + 2:off(va) + 4],
                        EPILOGUE))
    return out


def main(argv: list[str]) -> int:
    stop = None
    if "--stop" in argv:
        i = argv.index("--stop")
        stop = argv[i + 1]
        if stop not in STOPS:
            raise SystemExit(f"--stop: one of {', '.join(STOPS)}")
        del argv[i:i + 2]
    fail_reboot = "--fail-reboot" in argv
    if fail_reboot:
        argv.remove("--fail-reboot")
    late = "--panel-late" in argv        # display init right before the jump, not at iBEC start
    if late:
        argv.remove("--panel-late")
    fail_log = "--fail-log" in argv      # only save the message (NVRAM/env t4fail), stay in recovery
    if fail_log:
        argv.remove("--fail-log")
    panel = None
    if "--panel" in argv:   # --panel 14=xx,15=xx,16=xx,18=xx (hex PMU LDO enable values of a working display)
        i = argv.index("--panel")
        panel = [(int(k, 16), int(v, 16)) for k, v in (kv.split("=") for kv in argv[i + 1].split(","))]
        del argv[i:i + 2]
    if len(argv) != 2:
        sys.stderr.write(__doc__)
        return 2
    img = bytearray(Path(argv[0]).read_bytes())
    for line in patch(img, stop, panel, fail_reboot, fail_log, late):
        print("  " + line)
    Path(argv[1]).write_bytes(img)
    print(f"wrote {argv[1]}")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))

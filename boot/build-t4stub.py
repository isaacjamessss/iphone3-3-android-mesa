#!/usr/bin/env python3
"""Build the fixed-address Linux boot stub for the touch4-idroid Android payload.

Replicates the touch4-idroid handoff's verified layout, self-contained:
  kernel  copied 0x42000000 -> 0x02000000 (their stub does the same copy)
  initrd  at 0x09000000 (0x0 window: proven writable for 46 MB)
  ATAGs   at 0x100 (MEM 256M, INITRD2 at 0x09000000, machine 3564)
  jump    r0=0, r1=3564, r2=0x100, pc=0x02000000

Status colors at the framebuffer (physical 0x0F700000 per UI0 register):
  magenta = stub running, red = kernel missing at 0x02000000,
  green = kernel copied+verified (then delay, ATAGs, jump).

Usage: build-t4stub.py [out.bin]
"""
import os
import struct
import sys

RUN = 0x04200000   # MUST match the oibsend load/go address (was 0x04000000: ATAGs copied from junk -> kernel default 16MB, no cmdline/initrd)
KERNEL_SRC = 0x44000000          # zImage entry word hardcodes 0x44000000!
KERNEL = 0x44000000              # jump target = the zImage entry
KERNEL_LEN = 0x1493BC
KERNEL_MAGIC = 0xE51FF004
ENTRY_OFF = 0x20
# Mainline (n90 6.x) zImage: T4_KERNEL_ADDR=0x02000000 (low RAM alias: AUTO_ZRELADDR derives PHYS_OFFSET from the
# load address and the DT says RAM is at 0), entered at +0, first word 0xE1A00000 (mov r0,r0).
if os.environ.get("T4_KERNEL_ADDR"):
    KERNEL = KERNEL_SRC = int(os.environ["T4_KERNEL_ADDR"], 0)   # no copy needed: src == dst
    ENTRY_OFF = int(os.environ.get("T4_KERNEL_ENTRY_OFF", "0"), 0)
    KERNEL_MAGIC = int(os.environ.get("T4_KERNEL_MAGIC", "0xE1A00000"), 0)
    KERNEL_LEN = 4
INITRD = int(os.environ.get("T4_INITRD_ADDR", "0x09000000"), 0)   # 0x10000000 = above the framebuffer (big initrds)
INITRD_SIZE = 0x02C5AD75        # stock t4-initrd.bin (gzip) length
RD_KB = 0x14481                 # its uncompressed size in KB
# T4_INITRD=/path/to/initrd.bin builds the ATAGs for a different initrd
# (the kernel reads exactly INITRD_SIZE bytes - a wrong size = truncated
# initramfs = "RAMDISK: EOF while reading compressed data" panic).
if os.environ.get("T4_INITRD"):
    import gzip as _gz
    _d = open(os.environ["T4_INITRD"], "rb").read()
    INITRD_SIZE = len(_d)
    if _d[:6] == b"\xfd7zXZ\x00":   # xz initramfs (CONFIG_RD_XZ)
        import lzma as _lz
        RD_KB = (len(_lz.decompress(_d)) + 1023) // 1024
    else:
        RD_KB = (len(_gz.decompress(_d)) + 1023) // 1024
# T4_MEM_MB=512: iPhone 4 has 512 MB (DRAM 0x40000000, mirrored at phys 0; verified
# 0x18000000 != 0x08000000 and == 0x58000000). Default 256 = iPod touch 4 (T4 origin).
MEM_SIZE = int(os.environ.get("T4_MEM_MB", "256")) << 20
MACHINE = 3564
FB = 0x0F700000
FB_FILL_END = 0x0FA00000
DELAY = 0x00800000
MAGENTA = 0x00FF00FF
RED = 0x00FF0000
GREEN = 0x0000FF00
CMDLINE = (b"console=t4fb0 loglevel=4 rdinit=/init panic=0 "
           b"t4fb=0x0F700000 noalign")
CMDLINE += os.environ.get("T4_CMDLINE_APPEND", "").encode()   # e.g. " t4pcless" (PC-less app boot)   # run6 had loglevel=8 ignore_loglevel slub_debug=FZPU t4_test=..


def w(*vals):
    return b"".join(struct.pack("<I", v) for v in vals)


def build():
    cl = CMDLINE + b"\x00"
    cl_pad = cl + b"\x00" * ((-len(cl)) % 4)
    atags = b"".join([
        w(5, 0x54410001, 1, 0x1000, 0),
        w(4, 0x54410002, MEM_SIZE, 0),
        w(5, 0x54410004, 0, RD_KB, 0),
        w(4, 0x54420005, INITRD, INITRD_SIZE),
        w(len(cl_pad) // 4 + 2, 0x54410009), cl_pad,
        w(0, 0),
    ])
    REC, STB1 = int(os.environ.get("T4_REC", "0x0F600000"), 0), 0x31425453   # T4_REC: PC-less crumbs 0x0D000040
    NINS = 60
    pool_off = NINS * 4
    atag_addr = RUN + pool_off + 16 * 4
    values = [FB, FB_FILL_END, MAGENTA, KERNEL_SRC, KERNEL, KERNEL_LEN,
              KERNEL_MAGIC, RED, GREEN, DELAY, atag_addr,
              atag_addr + len(atags), MACHINE,
              KERNEL + ENTRY_OFF,  # entry = after the ARM vector table (iDroid); +0 for mainline zImage
                               # (vectors at +0..+0x1F are hang-stubs;
                               #  the real code starts with `b` at +0x20)
              REC, STB1]

    def L(rt, slot, addr):
        return 0xE59F0000 | (rt << 12) | (pool_off + 4 * slot - (addr + 8))

    ins = [
        L(0, 0, 0x00), L(1, 1, 0x04), L(2, 2, 0x08),   # paint magenta
        0xE4802004, 0xE1500001, 0x1AFFFFFC,
        L(0, 3, 0x18), L(1, 4, 0x1C), L(2, 5, 0x20),   # copy kernel
        0xE4903004, 0xE4813004, 0xE2522004, 0x1AFFFFFB,
        L(0, 4, 0x34), 0xE5900000, L(1, 6, 0x3C),      # verify magic
        0xE1500001, 0x0A000006,                        # beq green (0x64)
        L(0, 0, 0x48), L(1, 1, 0x4C), L(2, 7, 0x50),   # paint red
        0xE4802004, 0xE1500001, 0x1AFFFFFC,
        0xEAFFFFFE,                                    # hang (fail)
        L(0, 0, 0x64), L(1, 1, 0x68), L(2, 8, 0x6C),   # paint green
        0xE4802004, 0xE1500001, 0x1AFFFFFC,
        L(3, 9, 0x7C), 0xE2533001, 0x1AFFFFFD,         # delay
        L(3, 10, 0x88), 0xE3A04C01, L(5, 11, 0x90),    # copy atags
        0xE4930004, 0xE4840004, 0xE1530005, 0x1AFFFFFB,
        # --- diagnostic record @REC (0xA4) ---
        L(6, 14, 0xA4), L(7, 15, 0xA8),
        0xE4867004,                                    # str r7,[r6],#4  'STB1'
        0xE3A00C01, 0xE4860004,                        # r2 value (0x100)
        0xEE110F10, 0xE4860004,                        # SCTLR
        0xEE120F10, 0xE4860004,                        # TTBR0
        0xE2866010,                                    # add r6,r6,#0x10 -> +0x20
        0xE3A04C01,                                    # mov r4,#0x100
        0xE4940004, 0xE4860004,                        # ldr r0,[r4],#4; str r0,[r6],#4
        # (loop control below)
    ]
    ins += [0xE316001F, 0x1AFFFFFB]                    # tst r6,#0x1F; bne copy
    base = len(ins) * 4
    ins += [0xE3A00000, L(1, 12, base + 4), 0xE3A02C01,   # r0=0, r1=mach, r2=0x100
            L(15, 13, base + 12)]                          # ldr pc, =kernel
    assert len(ins) == NINS, len(ins)
    if os.environ.get("QUIET", "") not in ("", "0"):
        # NOP the magenta paint (0x00-0x14) and green paint + delay
        # (0x64-0x84); red "kernel missing" + hang stays. Layout unchanged.
        NOP = 0xE1A00000
        for i in list(range(0x00 // 4, 0x18 // 4)) + list(range(0x64 // 4, 0x88 // 4)):
            ins[i] = NOP
    stub = w(*ins) + w(*values) + atags
    return stub


if __name__ == "__main__":
    out = sys.argv[1] if len(sys.argv) > 1 else "stub.bin"
    stub = build()
    open(out, "wb").write(stub)
    print("wrote %s (%d bytes)" % (out, len(stub)))

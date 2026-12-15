#!/usr/bin/env python3
"""The files the patched n92 iBEC's `upgrade` boot loads from System's root.

    make-pcless-n92.py --stub STUB.bin --zimage zImage [--initrd INITRD] --out DIR

writes DIR/kernelcache, DIR/ramdisk, DIR/devicetree, DIR/applelogo: plaintext img3s
(after kloader iBEC has no GID key), their containers taken from the 10B329 IPSW's own
images in ipsw/ (tags kept, KBAGs dropped: img3pack.py next to this script).

kernelcache  a 32-bit ARM Mach-O, one segment at vmaddr 0x80000000 (entry there), in
             Apple's complzss wrapper (all-literal LZSS: iBEC's decoder takes it as is):
               +0x000  relocator (ARM, position independent; source relocator.S)
               +0x?..  table {src_off, dst, len} x N, 0-terminated
               +0x1000 STUB  (tools/build-t4stub.py output) -> copied to 0x04200000
               +0x2000 zImage                                -> copied to 0x44000000
             iBEC's Mach-O loader places segments relative to the first one's 1 MB-aligned
             vmaddr plus a base passed by its caller (not pinned down statically: the iOS
             kernel's suggests DRAM 0x40000000), so the relocator finds where it landed
             (adr) and copies stub + zImage to the fixed addresses the stub expects.  It
             runs with the MMU and caches off (the patched jump calls iBEC's CPU quiesce
             first), so the stub's low aliases (0x04200000, ATAGs at 0x100, fb 0x0F700000)
             work as under openiBoot, and jumps to the stub (r0 = 0).
ramdisk      iBEC loads /boot/ramdisk (img3 rdsk) raw to 0x48000000, at most 0x4000000
             (64 MB) -- that IS the initrd: build the stub with T4_INITRD=<initrd>
             T4_INITRD_ADDR=0x08000000 (low alias of 0x48000000) T4_MEM_MB=512.
             Without --initrd: a page of zeroes (iBEC requires the file).
devicetree   10B329's DeviceTree.n92ap, decrypted (iBEC requires one; Linux ignores it)
applelogo    10B329's applelogo@2x.s5l8930x, decrypted -- iBEC shows it, i.e. inits the
             display (on the 4S that mattered; see README.md)

Limits from iBEC (iBoot-1537.9.55): the complzss uncompressed size must be <= 0x3f00000
(check at 0x5ff1a038); it is decompressed into the heap (size not measured: keep the
kernelcache small -- stub + zImage is ~1.6 MB).
"""
from __future__ import annotations

import argparse
import os
import struct
import subprocess
import sys
import tempfile
import zlib
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))   # img3pack.py lives next to this script
from img3pack import pack_plain, parse_tags  # noqa: E402

VMADDR = 0x80000000
SEG_FILEOFF = 0x1000
COMP_DATA_OFF = 0x180
LOAD_MAX = 0x3F00000
STUB_OFF, ZIMAGE_OFF = 0x1000, 0x2000
STUB_RUN = 0x04200000        # tools/build-t4stub.py RUN
ZIMAGE_AT = 0x44000000       # stub KERNEL (zImage entry word hardcodes it)
RAMDISK_AT = 0x48000000
RAMDISK_MAX = 0x4000000


def relocator(table: list[tuple[int, int, int]]) -> bytes:
    """Assemble relocator.S with the copy table appended (clang + ld.lld)."""
    src = (HERE / "relocator.S").read_text()
    words = "".join(f"\t.word {s:#x}, {d:#x}, {n:#x}\n" for s, d, n in table) + "\t.word 0, 0, 0\n"
    src = src.replace("@@TABLE@@", words).replace("@@STUB_RUN@@", hex(STUB_RUN))
    src = src.replace("@@ZIMAGE24@@", hex(ZIMAGE_AT + 0x24)).replace("@@ZIMAGE@@", hex(ZIMAGE_AT))
    with tempfile.TemporaryDirectory() as td:
        t = Path(td)
        (t / "r.S").write_text(src)
        subprocess.run(["clang", "--target=armv7a-none-eabi", "-marm", "-c", t / "r.S", "-o", t / "r.o"], check=True)
        subprocess.run(["llvm-objcopy", "-O", "binary", "--only-section=.text", t / "r.o", t / "r.bin"], check=True)
        code = (t / "r.bin").read_bytes()
    if len(code) > STUB_OFF:
        raise SystemExit("relocator does not fit before the stub")
    return code


def macho(seg: bytes, entry: int = VMADDR) -> bytes:
    vmsize = (len(seg) + 0xFFF) & ~0xFFF
    lc_seg = struct.pack("<II16sIIIIIIII", 1, 56, b"__TEXT", VMADDR, vmsize, SEG_FILEOFF, len(seg), 7, 5, 0, 0)
    state = [0] * 17
    state[15] = entry
    state[16] = 0x1D3
    lc_thr = struct.pack("<IIII", 5, 16 + 68, 1, 17) + struct.pack("<17I", *state)
    cmds = lc_seg + lc_thr
    head = struct.pack("<IIIIIII", 0xFEEDFACE, 12, 9, 2, 2, len(cmds), 1)
    return head + cmds + b"\0" * (SEG_FILEOFF - len(head) - len(cmds)) + seg


def complzss(plain: bytes) -> bytes:
    body = bytearray()
    for r in range(0, len(plain), 8):
        chunk = plain[r:r + 8]
        body += b"\xff" + chunk
    head = struct.pack(">4s4sIII", b"comp", b"lzss", zlib.adler32(plain) & 0xFFFFFFFF, len(plain), len(body))
    return head + b"\0" * (COMP_DATA_OFF - len(head)) + bytes(body)


def plain_img3(template: Path, data: bytes) -> bytes:
    t = template.read_bytes()
    out = pack_plain(t, data)
    if any(tag == b"GABK" for _, tag, _, _ in parse_tags(out)):
        raise SystemExit(f"{template}: KBAG survived")
    return out


def rdsk_template(krnl_img3: bytes) -> bytes:
    """The IPSW's kernelcache container re-labelled rdsk (no ramdisk fetched)."""
    r = bytearray(krnl_img3)
    r[16:20] = b"rdsk"[::-1]
    for o, tag, _tl, _dl in parse_tags(krnl_img3):
        if tag == b"EPYT":
            r[o + 12:o + 16] = b"rdsk"[::-1]
    return bytes(r)


def main() -> int:
    global ZIMAGE_AT
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--stub", type=Path, required=True)
    ap.add_argument("--zimage", type=Path, required=True)
    ap.add_argument("--initrd", type=Path)
    ap.add_argument("--ipsw-dir", type=Path, default=HERE / "ipsw")
    ap.add_argument("--out", type=Path, required=True)
    ap.add_argument("--zimage-at", type=lambda v: int(v, 0), default=ZIMAGE_AT,
                    help="where the zImage is copied and entered (mainline: 0x02000000, the low alias)")
    a = ap.parse_args()

    stub, zimg = a.stub.read_bytes(), a.zimage.read_bytes()
    if len(stub) > ZIMAGE_OFF - STUB_OFF:
        raise SystemExit("stub larger than 4 KiB")
    ZIMAGE_AT = a.zimage_at
    off = ZIMAGE_AT & 0x3fffffff                  # DRAM offset (0x4xxxxxxx and its low alias)
    if ZIMAGE_AT == 0x44000000 and ZIMAGE_AT + len(zimg) > STUB_RUN + 0x40000000:
        raise SystemExit("zImage would overlap the stub at 0x44200000")
    if off < 0x8000 or off + len(zimg) > (RAMDISK_AT & 0x3fffffff):
        raise SystemExit("zImage would overlap the ATAGs/kernel base or the ramdisk at 0x48000000")
    pad4 = lambda n: (n + 3) & ~3
    # 2026-12-07: the relocator enters the kernel itself; from the stub only its ATAG block is used
    atag_off = stub.find(struct.pack("<II", 5, 0x54410001))
    if atag_off < 0:
        raise SystemExit("no ATAG_CORE in the stub")
    table = [(STUB_OFF + atag_off, 0x1000, pad4(len(stub) - atag_off)), (ZIMAGE_OFF, ZIMAGE_AT, pad4(len(zimg)))]
    code = relocator(table)
    seg = bytearray(code.ljust(STUB_OFF, b"\0") + stub.ljust(ZIMAGE_OFF - STUB_OFF, b"\0") + zimg)
    seg += b"\0" * (-len(seg) % 4)
    image = macho(bytes(seg))
    comp = complzss(image)
    if len(image) > LOAD_MAX or len(comp) > LOAD_MAX:
        raise SystemExit("kernelcache over iBEC's 0x3f00000 limit")

    d = a.ipsw_dir
    krnl_t = d / "kernelcache.release.n92"
    out = {
        "kernelcache": plain_img3(krnl_t, comp),
        "devicetree": plain_img3(d / "DeviceTree.n92ap.img3", (d / "DeviceTree.dec").read_bytes()),
        "applelogo": plain_img3(d / "applelogo@2x.s5l8930x.img3", (d / "applelogo.dec").read_bytes()),
    }
    rd = a.initrd.read_bytes() if a.initrd else b"\0" * 4096
    if len(rd) > RAMDISK_MAX:
        raise SystemExit(f"initrd {len(rd) >> 20} MiB: iBEC loads /boot/ramdisk up to 64 MiB")
    out["ramdisk"] = pack_plain(rdsk_template(krnl_t.read_bytes()), rd)
    a.out.mkdir(parents=True, exist_ok=True)
    for name, data in out.items():
        (a.out / name).write_bytes(data)
        print(f"  {name:<12} {data[16:20][::-1].decode()}  {len(data):>10} bytes")
    print(f"  relocator {len(code)} bytes; table {[(hex(s), hex(t), n) for s, t, n in table]}")
    return 0


if __name__ == "__main__":
    sys.exit(main())

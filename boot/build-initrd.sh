#!/usr/bin/env bash
# build-initrd.sh TREE OUTDIR -- the boot ramdisk (initramfs) and its matching boot stub.
#   OUTDIR/initrd.bin  gzip'd newc cpio of TREE, all files owned by root
#   OUTDIR/stub.bin    the boot stub: it hands the kernel the initrd's address + EXACT size (ATAGs)
# The prebuilt stub (boot/stub-n92-flash51.bin) says 1542115 bytes: an initrd that is smaller is
# padded with zeroes to that size (the kernel skips the padding) and the stub is used as is.
# A bigger initrd gets a new stub from boot/build-t4stub.py with the same settings.
set -euo pipefail
B=$(cd "$(dirname "$0")" && pwd)
TREE=$1 OUT=$2
STUB=$B/stub-n92-flash51.bin
mkdir -p "$OUT"
STUB_SIZE=$(python3 -c "import struct,sys; print(struct.unpack_from('<I', open(sys.argv[1],'rb').read(), 0x174)[0])" "$STUB")
(cd "$TREE" && find . -mindepth 1 | LC_ALL=C sort | cpio -o -H newc -R 0:0 --quiet) | gzip -9n > "$OUT/initrd.bin"
SZ=$(stat -c %s "$OUT/initrd.bin")
if [ "$SZ" -le "$STUB_SIZE" ]; then
    truncate -s "$STUB_SIZE" "$OUT/initrd.bin"
    cp "$STUB" "$OUT/stub.bin"
    echo "   initrd: $SZ bytes, padded to the stub's $STUB_SIZE"
else
    # same stub settings as the prebuilt one: mainline zImage entered at 0x02000000, initrd at
    # 0x08000000 (= 0x48000000, where iBEC loads /ramdisk), 496 MB RAM, no checkpoint colours
    QUIET=1 T4_KERNEL_ADDR=0x02000000 T4_INITRD="$OUT/initrd.bin" T4_INITRD_ADDR=0x08000000 T4_MEM_MB=496 \
        python3 -I "$B/build-t4stub.py" "$OUT/stub.bin" >/dev/null
    echo "   initrd: $SZ bytes (bigger than the prebuilt stub's $STUB_SIZE): new stub built"
fi

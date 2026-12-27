#!/usr/bin/env bash
# build-initrd.sh TREE OUTDIR -- the boot ramdisk (initramfs) and its matching boot stub.
#   OUTDIR/initrd.bin  gzip'd newc cpio of TREE, all files owned by root
#   OUTDIR/stub.bin    boot/stub-n92-flash51.bin with this initrd's exact size written into its
#                      ATAG_INITRD2 tag (phys 0x08000000 = bus 0x48000000, where iBEC loads /ramdisk).
#                      Only that one word changes; build-t4stub.py is the stub's source.
set -euo pipefail
B=$(cd "$(dirname "$0")" && pwd)
TREE=$1 OUT=$2
mkdir -p "$OUT"
# mount points that /init expects; git does not keep empty folders
(cd "$TREE" && mkdir -p dev mnt newroot proc sys t4 tmp && chmod 755 dev mnt newroot proc sys t4 tmp)
(cd "$TREE" && find . -mindepth 1 | LC_ALL=C sort | cpio -o -H newc -R 0:0 --quiet) | gzip -9n > "$OUT/initrd.bin"
python3 -I - "$B/stub-n92-flash51.bin" "$OUT/initrd.bin" "$OUT/stub.bin" <<'EOF'
import os, struct, sys
d = bytearray(open(sys.argv[1], "rb").read())
tag = struct.pack("<III", 4, 0x54420005, 0x08000000)     # size in words, ATAG_INITRD2, start address
if d.count(tag) != 1:
    sys.exit("the boot stub has no ATAG_INITRD2 for 0x08000000")
size = os.path.getsize(sys.argv[2])
struct.pack_into("<I", d, d.index(tag) + 12, size)
open(sys.argv[3], "wb").write(d)
print(f"   initrd: {size} bytes (size written into the boot stub)")
EOF

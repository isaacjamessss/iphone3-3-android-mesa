#!/usr/bin/env python3
"""mksparse.py IMAGE OUT -- stream of the 8 KiB blocks mke2fs touched (image pre-filled with 0xA5).
Format: b'T4SP' u64 image_size; then records u64 offset, u32 length, data; ends with length 0."""
import struct, sys
B, SENT, CAP = 8192, b'\xa5' * 8192, 1 << 20
img, out = sys.argv[1], sys.argv[2]
f = open(img, 'rb'); size = f.seek(0, 2); f.seek(0)
o = open(out, 'wb'); o.write(b'T4SP' + struct.pack('<Q', size))
run_off, run = None, bytearray(); sent = 0
def flush():
    global run_off, run, sent
    if run:
        o.write(struct.pack('<QI', run_off, len(run))); o.write(run); sent += len(run)
    run_off, run = None, bytearray()
off = 0
while off < size:
    b = f.read(B)
    if b == SENT:
        flush()
    else:
        if run_off is None: run_off = off
        run += b
        if len(run) >= CAP: flush()
    off += B
flush(); o.write(struct.pack('<QI', 0, 0)); o.close()
print('%s: %d of %d bytes to write (%.1f%%)' % (img, sent, size, 100.0 * sent / size))

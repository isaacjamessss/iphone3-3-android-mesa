#!/usr/bin/env python3
"""img3dec.py IMG3 IV KEY OUT -- decrypt an img3's DATA payload (AES-256-CBC).
The encrypted region is the DATA length rounded up to 16 bytes (the tag carries the padding):
decrypt all of it, then keep the DATA length."""
import struct, sys
from cryptography.hazmat.primitives.ciphers import Cipher, algorithms, modes
d = open(sys.argv[1], "rb").read(); iv = bytes.fromhex(sys.argv[2]); key = bytes.fromhex(sys.argv[3])
off = 20
while off < len(d):
    mag, tot, dl = struct.unpack_from("<III", d, off)
    if mag == 0x44415441:  # 'DATA'
        n = (dl + 15) & ~15
        if 12 + n > tot:
            sys.exit("DATA tag shorter than its padded payload")
        c = Cipher(algorithms.AES(key), modes.CBC(iv)).decryptor()
        out = (c.update(d[off + 12:off + 12 + n]) + c.finalize())[:dl]
        open(sys.argv[4], "wb").write(out); print("DATA", dl); break
    off += tot
else:
    sys.exit("no DATA tag")

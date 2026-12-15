#!/usr/bin/env python3
"""Fetch selected members of a remote zip via HTTP range requests."""
import sys, struct, zlib, urllib.request, re
def rng(url, a, b):
    r = urllib.request.Request(url, headers={'Range': f'bytes={a}-{b}'})
    return urllib.request.urlopen(r).read()
url, out, pats = sys.argv[1], sys.argv[2], sys.argv[3:]
size = int(urllib.request.urlopen(urllib.request.Request(url, method='HEAD')).headers['Content-Length'])
tail = rng(url, size-65536, size-1)
i = tail.rfind(b'PK\x05\x06')
cd_size, cd_off = struct.unpack_from('<II', tail, i+12)
cd = rng(url, cd_off, cd_off+cd_size-1)
p = 0
while p < len(cd) and cd[p:p+4] == b'PK\x01\x02':
    meth, = struct.unpack_from('<H', cd, p+10)
    csz, usz, nl, el, cl = struct.unpack_from('<IIHHH', cd, p+20)
    lho, = struct.unpack_from('<I', cd, p+42)
    name = cd[p+46:p+46+nl].decode()
    p += 46+nl+el+cl
    if not any(re.search(x, name) for x in pats): continue
    h = rng(url, lho, lho+29)
    off = lho+30+struct.unpack_from('<H', h, 26)[0]+struct.unpack_from('<H', h, 28)[0]
    data = rng(url, off, off+csz-1)
    if meth == 8: data = zlib.decompress(data, -15)
    fn = out + '/' + name.split('/')[-1]
    open(fn, 'wb').write(data); print(name, len(data))

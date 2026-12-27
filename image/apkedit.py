#!/usr/bin/env python3
"""apkedit.py -- the small changes this port makes to Google's own APKs, done on your PC so that no Google
APK has to be stored in this repository. Needs only python3 + cryptography (no Java, no Android SDK).

  apkedit.py kk-framework  IN OUT   KitKat framework-res.apk: "emulated" shared storage (MTP, one /sdcard)
  apkedit.py kk-keyguard   IN OUT   KitKat Keyguard.apk: lock-screen clock no longer cut off at 320x480
  apkedit.py lp-framework  IN OUT   5.1 framework-res.apk: emulated storage + black Settings themes
  apkedit.py lp-settings   IN OUT   5.1 Settings.apk: black background
  LIGHT=1 keeps Android's white Settings (lp-framework: storage change only; lp-settings: plain copy).

Every edit keeps sizes and checks the old value first: another version of the APK stops with an error.
The result is aligned like zipalign does and signed (JAR signature, v1) with AOSP's PUBLIC platform test
key (image/aosp-testkey, from android.googlesource.com build/target/product/security), the same key
Google's SDK images are signed with. It protects nothing; it only has to be the key the system expects.
"""
import base64
import hashlib
import os
import struct
import sys
import warnings
import zipfile

from cryptography import x509
from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.serialization import pkcs7

u16=lambda b,o:struct.unpack_from('<H',b,o)[0]; u32=lambda b,o:struct.unpack_from('<I',b,o)[0]
class Arsc:
    def __init__(s,data):
        s.b=bytearray(data); s.e={}; o=u16(s.b,2)
        while o<len(s.b):
            t,h,z=u16(s.b,o),u16(s.b,o+2),u32(s.b,o+4)
            if t==0x200: s.pkg(o,h,z)
            o+=z
    def pkg(s,p,h,z):
        pid=u32(s.b,p+8); o=p+h
        while o<p+z:
            t,hh,zz=u16(s.b,o),u16(s.b,o+2),u32(s.b,o+4)
            if t==0x201:
                tid=s.b[o+8]; n=u32(s.b,o+12); st=u32(s.b,o+16)
                for i in range(n):
                    x=u32(s.b,o+hh+4*i)
                    if x!=0xffffffff: s.e.setdefault(pid<<24|tid<<16|i,[]).append(o+st+x)
            o+=zz
    def parent(s,rid,old,new):
        n=0
        for o in s.e[rid]:
            if u16(s.b,o+2)&1 and u32(s.b,o+8)==old: struct.pack_into('<I',s.b,o+8,new); n+=1
        assert n==1,(hex(rid),n)
    def bag(s,rid,attr,old,new):
        n=0
        for o in s.e[rid]:
            if not u16(s.b,o+2)&1: continue
            for k in range(u32(s.b,o+12)):
                q=o+16+12*k
                if u32(s.b,q)==attr:
                    assert old is None or u32(s.b,q+8)==old,(hex(rid),hex(u32(s.b,q+8))); s.b[q+7]=1; struct.pack_into('<I',s.b,q+8,new); n+=1
        assert n==1,(hex(rid),hex(attr),n)
    def color(s,rid,argb):
        for o in s.e[rid]:
            q=o+u16(s.b,o); assert not u16(s.b,o+2)&1; s.b[q+3]=0x1c; struct.pack_into('<I',s.b,q+4,argb)
def xmlref(d,m,want=None):
    d=bytearray(d); n=0
    for a,c in m.items():
        A=struct.pack('<HBBI',8,0,1,a); i=d.find(A)
        while i>=0: d[i:i+8]=struct.pack('<HBBI',8,0,1,c); n+=1; i=d.find(A,i+8)
    assert n and (want is None or n==want),n; return bytes(d),n
WHITE,BLACK,FLOAT=0x0106000b,0x0106000c,0x010600cd; BG,PRIM,PDARK=0x01010031,0x01010433,0x01010434; G9,G95=0x010600f4,0x010600f5
def fw(d):
    r=Arsc(d)
    for rid,old,new,bg in ((0x01030233,0x01030238,0x01030224,BLACK),(0x010304b7,0x010304b3,0x010304ae,FLOAT),(0x010304b8,0x010304b6,0x010304b2,FLOAT),
        (0x010304b9,0x0103023e,0x0103022a,BLACK),(0x010304ba,0x010304ab,0x010304aa,BLACK),(0x010304bb,0x010304ad,0x010304ac,FLOAT)):
        r.parent(rid,old,new); r.bag(rid,BG,WHITE,bg); r.bag(rid,PRIM,G9,BLACK); r.bag(rid,PDARK,G95,BLACK)
    return bytes(r.b)
def st(d):
    r=Arsc(d); r.parent(0x7f0a0040,0x0103023a,0x01030226); r.parent(0x7f0a004b,0x0103023a,0x01030226); r.parent(0x7f0a0048,0x0103023f,0x0103022b); r.bag(0x7f0a0048,BG,WHITE,BLACK)
    r.color(0x7f080033,0xff000000)          # dashboard background
    r.color(0x7f080034,0xff212121)          # on/off bar
    return bytes(r.b)
man={0x0103023a:0x01030226,0x01030239:0x01030225,0x0103023f:0x0103022b,0x01030241:0x0103022e,0x01030245:0x01030232}

def poke(off, old, new):
    """one byte in one file, only if the old value is there"""
    def f(d):
        assert d[off] == old, f"byte {off:#x} is {d[off]:#x}, expected {old:#x}: not the APK this edit was made for"
        return d[:off] + bytes([new]) + d[off + 1:]
    return f


def manifest_themes(d):
    for a, c in man.items():
        d = d.replace(struct.pack('<HBBI', 8, 0, 1, a), struct.pack('<HBBI', 8, 0, 1, c))
    return d


KEY = os.path.join(os.path.dirname(os.path.abspath(__file__)), "aosp-testkey")


def lines(k, v):                       # JAR manifest: at most 72 bytes a line, continuation starts with a space
    b = f"{k}: {v}".encode(); out = b[:70]; b = b[70:]
    while b:
        out += b"\r\n " + b[:69]; b = b[69:]
    return out + b"\r\n"


def signature(files):
    """files: [(name, data)] -> the three META-INF files"""
    b64 = lambda d: base64.b64encode(hashlib.sha1(d).digest()).decode()
    main = lines("Manifest-Version", "1.0") + lines("Created-By", "1.0 (apkedit)") + b"\r\n"
    mf, sf = main, b""
    for n, d in files:
        s = lines("Name", n) + lines("SHA1-Digest", b64(d)) + b"\r\n"
        mf += s; sf += lines("Name", n) + lines("SHA1-Digest", b64(s)) + b"\r\n"
    sf = lines("Signature-Version", "1.0") + lines("Created-By", "1.0 (apkedit)") + \
        lines("SHA1-Digest-Manifest", b64(mf)) + b"\r\n" + sf
    key = serialization.load_der_private_key(open(KEY + "/platform.pk8", "rb").read(), None)
    cert = x509.load_pem_x509_certificate(open(KEY + "/platform.x509.pem", "rb").read())
    O = pkcs7.PKCS7Options
    rsa = pkcs7.PKCS7SignatureBuilder().set_data(sf).add_signer(cert, key, hashes.SHA256()).sign(
        serialization.Encoding.DER, [O.DetachedSignature, O.Binary, O.NoAttributes])
    return [("META-INF/MANIFEST.MF", mf), ("META-INF/PLATFORM.SF", sf), ("META-INF/PLATFORM.RSA", rsa)]


def rewrite(src, dst, edits):
    zi = zipfile.ZipFile(src); names = set(zi.namelist())
    missing = [n for n in edits if n not in names]
    if missing:
        sys.exit(f"{src}: no {missing} in it")
    out = []
    for i in zi.infolist():
        if i.filename.startswith("META-INF/"):
            continue
        d = zi.read(i)
        out.append((i, edits[i.filename](d) if i.filename in edits else d))
    sig = signature([(i.filename, d) for i, d in out])
    with zipfile.ZipFile(dst, "w") as zo:
        def add(name, data, ctype, date, attr=0):
            j = zipfile.ZipInfo(name, date); j.compress_type = ctype; j.external_attr = attr
            if ctype == zipfile.ZIP_STORED:    # stored files start on a 4-byte boundary (Android maps them)
                pad = -(zo.fp.tell() + 30 + len(name.encode())) % 4
                if pad:
                    j.extra = b"\0" * pad
            zo.writestr(j, data)
        for n, d in sig:
            add(n, d, zipfile.ZIP_DEFLATED, (2008, 2, 29, 0, 0, 0))
        for i, d in out:
            add(i.filename, d, i.compress_type, i.date_time, i.external_attr)


def main():
    if len(sys.argv) != 4:
        sys.exit(__doc__)
    what, src, dst = sys.argv[1:]
    light = os.environ.get("LIGHT") == "1"
    if what == "kk-framework":             # storage_list: primary="true" -> emulated="true" (attribute name index)
        e = {"res/xml/storage_list.xml": poke(0xE8, 0x6B, 0x6D)}
    elif what == "kk-keyguard":            # keyguard_security_height 345dp -> 322dp
        e = {"resources.arsc": poke(0x5C599, 0x59, 0x42)}
    elif what == "lp-framework":
        e = {"res/xml/storage_list.xml": poke(0xE8, 0x8B, 0x8D)}
        if not light:
            e["resources.arsc"] = fw
    elif what == "lp-settings":
        if light:
            open(dst, "wb").write(open(src, "rb").read()); return
        e = {"resources.arsc": st, "res/layout/dashboard_category.xml": lambda d: xmlref(d, {WHITE: BLACK}, 1)[0],
             "AndroidManifest.xml": manifest_themes}
    else:
        sys.exit(__doc__)
    with warnings.catch_warnings():
        warnings.simplefilter("ignore")
        rewrite(src, dst, e)


main()

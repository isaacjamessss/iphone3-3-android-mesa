#!/usr/bin/env python3
"""touch-cal.py IOREG.plist T4-TOUCH-INPUT -- put THIS phone's touch-screen calibration into the touch driver.

The iPhone 4 touch controller needs a per-unit calibration blob (256 bytes). iOS keeps it in the device
tree as `multi-touch-calibration`; `idevicediagnostics ioreg IODeviceTree` (libimobiledevice) prints it.
The userspace touch driver (boot/initrd/usr/sbin/t4-touch-input) carries it at file offset 0x19d90.
This repo ships the driver with zeroes there (a calibration identifies a phone, so none is published);
this script copies the phone's own blob in, in place.

  touch-cal.py --file CAL.bin T4-TOUCH-INPUT   use a 256-byte blob you saved yourself
"""
import plistlib
import sys

OFF, LEN = 0x19D90, 256


def find(o):
    if isinstance(o, dict):
        v = o.get("multi-touch-calibration")
        if isinstance(v, (bytes, bytearray)) and len(v) == LEN:
            return bytes(v)
        for x in o.values():
            r = find(x)
            if r:
                return r
    elif isinstance(o, list):
        for x in o:
            r = find(x)
            if r:
                return r
    return None


def main():
    a = sys.argv[1:]
    if len(a) == 3 and a[0] == "--file":
        cal = open(a[1], "rb").read()
    elif len(a) == 2:
        raw = open(a[0], "rb").read()
        i = raw.find(b"<?xml")
        cal = find(plistlib.loads(raw[i:] if i > 0 else raw))
    else:
        sys.exit(__doc__)
    if not cal or len(cal) != LEN:
        sys.exit("no 256-byte multi-touch-calibration found")
    if not any(cal):
        sys.exit("the calibration is all zeroes")
    drv = a[-1]
    b = bytearray(open(drv, "rb").read())
    cur = bytes(b[OFF:OFF + LEN])
    if cur != bytes(LEN) and cur != cal:
        sys.exit(f"{drv}: unexpected bytes at {OFF:#x} (not the repo's touch driver?)")
    b[OFF:OFF + LEN] = cal
    open(drv, "wb").write(b)
    print(f"   touch calibration installed ({LEN} bytes at {OFF:#x})")


if __name__ == "__main__":
    main()

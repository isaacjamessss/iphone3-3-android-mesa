#!/usr/bin/env bash
# boot-files.sh (./install.sh boot-files) -- phone in iOS, on USB. Makes Android bootable from iOS
# with one tap (the Ip4Boot app), no computer needed afterwards.
#  1. downloads 4 small files of Apple's iOS 6.1.3 firmware for this phone straight from Apple
#     (HTTP range requests, ~8 MB, not the 936 MB IPSW; no Apple file is stored in this repo),
#     decrypts them with the published 10B329 keys and patches Apple's iBEC bootloader so kloader can
#     start Linux from iOS's System partition (no signature checks, never writes NVRAM)
#  2. reads this phone's touch-screen calibration from iOS (idevicediagnostics) into the touch driver
#  3. builds the boot ramdisk + the "kernelcache" (boot stub + Linux 7.3.6 kernel in Apple's container)
#  4. installs on the phone: /linuxkernel /linuxrd /devicetree /applelogo (System root, ~11 MB;
#     /kernelcache and /ramdisk are hard links to the same files), /var/root/ip4/{kloader,iBEC.*},
#     /usr/bin/ip4boot and /Applications/Ip4Boot.app ("Android" on the home screen)
# Nothing of iOS is replaced. To remove: delete those files and the app.
#
# IPSW=/path/to/iPhone3,3_6.1.3_10B329_Restore.ipsw uses a local IPSW instead of downloading.
# OFFLINE=1 TOUCH_CAL=cal.bin: build everything into $WORK/payload without a phone (testing).
set -euo pipefail
. "$(dirname "$0")/lib.sh"
for t in python3 clang llvm-objcopy cpio gzip; do need "$t" "see ./install.sh check"; done
python3 -c 'import cryptography' 2>/dev/null || die "python3 'cryptography' is missing (python3-cryptography)"
BP=$REPO/boot/payload
W=$WORK/ipsw O=$WORK/payload; mkdir -p "$W" "$O"

if [ "${OFFLINE:-0}" != 1 ]; then ios_up; fi

# ---- 1. Apple's files --------------------------------------------------------------------------
URL=https://secure-appldnld.apple.com/iOS6.1/091-2351.20130319.Fe431/iPhone3,3_6.1.3_10B329_Restore.ipsw
if [ ! -f "$W/kernelcache.release.n92" ]; then
    if [ -n "${IPSW:-}" ]; then
        say "Extracting 4 files from $IPSW"
        unzip -o -j -q "$IPSW" 'Firmware/dfu/iBEC.n92ap.RELEASE.dfu' 'Firmware/all_flash/*/DeviceTree.n92ap.img3' \
            'Firmware/all_flash/*/applelogo@2x.s5l8930x.img3' 'kernelcache.release.n92' -d "$W"
    else
        say "Downloading 4 files of Apple's iOS 6.1.3 (10B329) firmware for this phone from Apple (~8 MB)"
        python3 -I "$BP/pzip.py" "$URL" "$W" 'iBEC\.n92ap\.RELEASE\.dfu$' 'DeviceTree\.n92ap\.img3$' \
            'applelogo@2x\.s5l8930x\.img3$' 'kernelcache\.release\.n92$'
    fi
fi
say "Decrypting (published 10B329 keys) and patching iBEC"
python3 -I "$BP/img3dec.py" "$W/iBEC.n92ap.RELEASE.dfu" da1a960590726a66f23d6418602d6e63 \
    6e8292914a5597610f7d76fdc25ee88ad5240c19591f071f4993cbdefa902019 "$W/iBEC.dec" >/dev/null
python3 -I "$BP/img3dec.py" "$W/DeviceTree.n92ap.img3" 1cb06e4050a72fca0b6884f0be6468d4 \
    7c11ffa50c2eb5d5e02712f2698d9245662b91a1da2b0acfe1804df8aec2013e "$W/DeviceTree.dec" >/dev/null
python3 -I "$BP/img3dec.py" "$W/applelogo@2x.s5l8930x.img3" 02c61d93a817034d49edb0ad1ef4e77e \
    ac48545272fa0c0bd806d9e9e9f3d923e650f5d114b1f9aeef4dd2da326e680c "$W/applelogo.dec" >/dev/null
# the 8 bytes iBoot32Patcher changes: signature checks off
python3 -I - "$W/iBEC.dec" "$W/iBEC.sigpatched" <<'EOF'
import sys
b = bytearray(open(sys.argv[1], "rb").read())
if b[0x200:0x20F] != b"iBEC for n92ap," or not b[0x280:0x290].startswith(b"iBoot-1537.9.55"):
    sys.exit("not the iOS 6.1.3 n92ap iBEC (decryption failed?)")
for off, old, new in [(0x18B58, "fff742fc", "00201860"),   # verify_shsh -> return 0
                      (0x19522, "04f0dbff", "01200120")]:  # debug-enabled
    if b[off:off + 4] != bytes.fromhex(old):
        sys.exit(f"unexpected bytes at {off:#x}")
    b[off:off + 4] = bytes.fromhex(new)
open(sys.argv[2], "wb").write(b)
EOF
# boot Linux from iOS's System partition, power the display, never write NVRAM
python3 -I "$BP/patch-ibec-upgrade-n92.py" --panel 14=7f,15=3f,16=6e,18=02 "$W/iBEC.sigpatched" "$O/iBEC.upgrade" >/dev/null
# iBEC.linux = the same iBEC loading /linuxkernel + /linuxrd instead of /kernelcache + /ramdisk
python3 -I - "$O/iBEC.upgrade" "$O/iBEC.linux" <<'EOF'
import sys
b = open(sys.argv[1], "rb").read()
for old, new in [(b"/boot/ramdisk\0", b"/boot/linuxrd\0"), (b"/boot/kernelcache\0", b"/boot/linuxkernel\0")]:
    assert len(old) == len(new) and b.count(old) == 1, old
    b = b.replace(old, new)
open(sys.argv[2], "wb").write(b)
EOF
info "iBEC.upgrade + iBEC.linux ready"

# ---- 2. touch calibration ------------------------------------------------------------------------
say "Touch-screen calibration (this phone's own)"
T=$WORK/initrd-tree
rm -rf "$T"; cp -a "$REPO/boot/initrd" "$T"
if [ -n "${TOUCH_CAL:-}" ]; then
    python3 -I "$REPO/boot/touch-cal.py" --file "$TOUCH_CAL" "$T/usr/sbin/t4-touch-input"
else
    need idevicediagnostics "libimobiledevice-utils / libimobiledevice"
    idevicediagnostics ioreg IODeviceTree > "$WORK/ioreg.plist" 2>/dev/null ||
        die "idevicediagnostics could not read the phone's device tree (unlock the phone and retry)"
    python3 -I "$REPO/boot/touch-cal.py" "$WORK/ioreg.plist" "$T/usr/sbin/t4-touch-input" ||
        die "no touch calibration found in the device tree"
    rm -f "$WORK/ioreg.plist"
fi

# ---- 3. ramdisk + kernelcache ---------------------------------------------------------------------
say "Building the boot ramdisk and kernel container"
bash "$REPO/boot/build-initrd.sh" "$T" "$WORK/initrd"
python3 -I "$BP/make-pcless-n92.py" --stub "$WORK/initrd/stub.bin" --zimage "$REPO/boot/zImage-dtb" \
    --initrd "$WORK/initrd/initrd.bin" --ipsw-dir "$W" --out "$O" --zimage-at 0x02000000 | sed 's/^/ /'

if [ "${OFFLINE:-0}" = 1 ]; then say "OFFLINE: boot files are in $O (nothing installed)"; exit 0; fi

# ---- 4. install on the phone ------------------------------------------------------------------------
say "Installing on the phone"
iosh 'which ldid >/dev/null 2>&1' || die "ldid is missing on the phone (Cydia: Link Identity Editor)"
iosh 'mount -uw / 2>/dev/null; true'
NEED=$(( ($(stat -c %s "$O/kernelcache") + $(stat -c %s "$O/ramdisk") + $(stat -c %s "$O/devicetree") + $(stat -c %s "$O/applelogo")) / 1024 ))
FREE=$(iosh "df -k / | tail -1" | awk '{print $4}')
HAVE=$(iosh 'for f in /linuxkernel /linuxrd /kernelcache /ramdisk /devicetree /applelogo; do [ -f $f ] && ls -l $f; done; true' | awk '{s+=$5} END {print int(s/1024)}')
info "iOS System: ${FREE} KB free (+${HAVE} KB of older boot files that get replaced), need ${NEED} KB"
[ $((FREE + HAVE)) -gt $((NEED + 2048)) ] || die "not enough free space on iOS's System partition"
ask "Install the boot files and the Ip4Boot app on the phone?" || { echo "Stopped (nothing installed)."; exit 1; }
iosh 'rm -f /linuxkernel /linuxrd /kernelcache /ramdisk; mkdir -p /var/root/ip4'
put "$O/kernelcache" /linuxkernel
put "$O/ramdisk" /linuxrd
put "$O/devicetree" /devicetree
put "$O/applelogo" /applelogo
# the app's "Boot Android" button checks for /kernelcache + /ramdisk + iBEC.upgrade: same files
iosh 'ln -f /linuxkernel /kernelcache && ln -f /linuxrd /ramdisk'
put "$O/iBEC.upgrade" /var/root/ip4/iBEC.upgrade
put "$O/iBEC.linux" /var/root/ip4/iBEC.linux
put "$REPO/ios/kloader" /var/root/ip4/kloader
put "$REPO/ios/ip4boot" /usr/bin/ip4boot
iosh 'chmod 755 /var/root/ip4/kloader /usr/bin/ip4boot'
A=/Applications/Ip4Boot.app
iosh "rm -rf $A.new && mkdir -p $A.new"
for f in "$REPO"/ios/Ip4Boot.app/*; do put "$f" "$A.new/$(basename "$f")"; done
iosh "cd $A.new && ldid -S Ip4Boot && ldid -S slate-helper && chown -R root:wheel . &&
      chmod 755 . Ip4Boot && chmod 4755 slate-helper && rm -rf $A && mv $A.new $A && su mobile -c uicache"
info "syncing (40 s)..."; iosh 'sync; sleep 40; sync'
iosh "$A/slate-helper check" | sed 's/^/   /'
say "Installed. Next: ./install.sh first-boot (what to do on the phone)"

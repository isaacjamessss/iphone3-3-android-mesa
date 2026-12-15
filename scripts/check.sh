#!/usr/bin/env bash
# check.sh -- is this PC ready, and (if one is plugged in) is the phone the right one? Writes nothing.
set -euo pipefail
. "$(dirname "$0")/lib.sh"

say "PC tools"
missing=0
chk() {  # chk CMD "package hint"
    if command -v "$1" >/dev/null 2>&1; then printf '   ok       %s\n' "$1"
    else printf '   MISSING  %-20s install: %s\n' "$1" "$2"; missing=1; fi
}
chk python3       "python3"
chk curl          "curl"
chk unzip         "unzip"
chk sha256sum     "coreutils"
chk fakeroot      "fakeroot"
chk debugfs       "e2fsprogs"
chk mke2fs        "e2fsprogs (1.43 or newer, for mke2fs -d)"
chk e2fsck        "e2fsprogs"
chk cpio          "cpio"
chk gzip          "gzip"
chk patch         "patch"
chk clang         "clang"
chk llvm-objcopy  "llvm (Debian/Ubuntu: llvm)"
chk ssh           "openssh-client"
chk iproxy        "libusbmuxd-tools / libusbmuxd"
chk ideviceinfo   "libimobiledevice-utils / libimobiledevice"
chk idevicediagnostics "libimobiledevice-utils / libimobiledevice"
if python3 -c 'import cryptography' 2>/dev/null; then echo "   ok       python3 cryptography"
else echo "   MISSING  python3 cryptography  install: python3-cryptography (or: pip install cryptography)"; missing=1; fi
if command -v mke2fs >/dev/null && ! mke2fs -h 2>&1 | grep -q -- '-d '; then
    echo "   TOO OLD  mke2fs has no -d option: install e2fsprogs 1.43 or newer"; missing=1; fi

say "Disk space in $WORK"
free_kb=$(df -Pk "$WORK" | awk 'NR==2 {print $4}')
info "$((free_kb / 1024 / 1024)) GB free; the build needs about 6 GB (Android image 3.5 GB + download + sparse copy)"
[ "$free_kb" -gt $((6 * 1024 * 1024)) ] || { warn "less than 6 GB free in $WORK (set WORK=/somewhere/bigger)"; missing=1; }

say "Phone"
if command -v ideviceinfo >/dev/null && p=$(ideviceinfo -k ProductType 2>/dev/null) && [ -n "$p" ]; then
    v=$(ideviceinfo -k ProductVersion 2>/dev/null || true)
    info "found: $p, iOS $v"
    [ "$p" = "$WANT_PRODUCT" ] || { warn "this port only supports $WANT_PRODUCT (iPhone 4 CDMA)"; missing=1; }
    [ "$v" = "$WANT_IOS" ] || { warn "iOS $WANT_IOS is required"; missing=1; }
    if [ "$p" = "$WANT_PRODUCT" ] && [ "$v" = "$WANT_IOS" ]; then
        ios_up
        iosh 'which ldid >/dev/null 2>&1' && info "ldid: ok" ||
            { warn "ldid missing on the phone (Cydia: Link Identity Editor)"; missing=1; }
        if iosh "ls $LINUX_PART" >/dev/null 2>&1; then
            info "Linux partition ($LINUX_PART): present -> skip './install.sh partitions'"
        else
            info "Linux partition: NOT present yet -> next: ./install.sh partitions"
        fi
        free=$(iosh "df -k / | tail -1" | awk '{print $4}')
        info "iOS System partition: $((free / 1024)) MB free (boot files need ~12 MB)"
    fi
else
    info "no iPhone on USB in iOS (fine for './install.sh image', needed for the other steps)"
fi

echo
if [ "$missing" = 0 ]; then echo "All good."; else echo "Fix the items above, then run ./install.sh check again."; exit 1; fi

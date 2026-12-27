#!/usr/bin/env bash
# flash-image.sh (./install.sh flash-image) -- phone in iOS, on USB.
# 1. reads the size of the phone's "Linux" partition (disk0s1s5)
# 2. copies the Wi-Fi chip's firmware from the phone's own iOS (Apple's file: it is never stored in
#    this repo) and gives it a MAC address (the phone's own, read with ideviceinfo; REAL_MAC=0 uses the
#    placeholder 02:1a:11:00:00:01). Both stay on your PC and phone.
#    Same for Bluetooth: the chip's patch (BCM43291A0, 17062 bytes) is cut out of iOS's /usr/sbin/BlueTool,
#    and the phone's own Bluetooth address is used (REAL_MAC=0: Android picks a random one).
# 3. builds an ext4 image of exactly the partition's size from $WORK/stage (image or image51)
# 4. iOS writes it to the partition (t4-sparseput, only the used blocks, ~5 MB/s) and verifies it.
#    This ERASES what was on the Linux partition (an older Android install and its data). iOS itself
#    and its partitions are not touched.
#
# Testing without a phone: DRY_RUN=1 PART_BYTES=<size> FW_DIR=<dir with uno.bin + uno.txt> builds
# the image (and the sparse stream) but does not connect to anything. Add BlueTool (iOS 6.1.3) to FW_DIR
# to include the Bluetooth patch. KEEP_IMG=1 keeps the plain ext4 image ($WORK/linuxdata.img) as well.
set -euo pipefail
. "$(dirname "$0")/lib.sh"
for t in mke2fs e2fsck debugfs python3 fakeroot; do need "$t" "see ./install.sh check"; done
ST=$WORK/stage
OS=$(staged_os)                       # which Android 'image' / 'image51' built: its folder in the stage
[[ "$OS" =~ ^(kk44gpu|lp51)$ ]] && [ -d "$ST/$OS/system" ] && [ -f "$FR_STATE" ] ||
    die "run ./install.sh image (Android 4.4) or ./install.sh image51 (Android 5.1) first"
A=$ST/$OS
say "Android to install: $(os_name "$OS")"

FW_SHA_TESTED=5f69434307ea5c9b96814ed14766b789bbd1861dc30e923b2e1a2d88b32c9338   # BCM4329 4.221.90.5
PLACEHOLDER_MAC=02:1a:11:00:00:01
FWD=$WORK/wifi-fw; mkdir -p "$FWD"

if [ "${DRY_RUN:-0}" = 1 ]; then
    SIZE=${PART_BYTES:?DRY_RUN needs PART_BYTES}
    [ -n "${FW_DIR:-}" ] || die "DRY_RUN needs FW_DIR (a folder with uno.bin + uno.txt)"
    MAC=$PLACEHOLDER_MAC
else
    ios_up
    iosh "ls $LINUX_PART" >/dev/null 2>&1 || die "the phone has no Linux partition yet: run ./install.sh partitions"
    say "Installing the iOS helper tools (t4-sparseput, devsize -> /var/root/mt)"
    ios_tools
    SIZE=$(iosh "/var/root/mt/devsize $LINUX_PART" | tr -d '\r')
    [[ "$SIZE" =~ ^[0-9]+$ ]] || die "could not read the size of $LINUX_PART"
    MAC=$PLACEHOLDER_MAC
    if [ "${REAL_MAC:-1}" = 1 ]; then
        m=$(ideviceinfo -k WiFiAddress 2>/dev/null | tr 'A-F' 'a-f' || true)
        [[ "$m" =~ ^([0-9a-f]{2}:){5}[0-9a-f]{2}$ ]] && MAC=$m || warn "could not read the phone's Wi-Fi MAC: using $PLACEHOLDER_MAC"
    fi
fi
say "Linux partition: $((SIZE / 1024 / 1024)) MiB"
USED=$(du -sm "$ST" | cut -f1)
[ "$SIZE" -gt $(( (USED + 600) * 1024 * 1024 )) ] || die "the Linux partition is too small for Android ($USED MiB + room for apps)"

# ---- Wi-Fi firmware (BCM4329) from the phone's iOS -----------------------------------------------
say "Wi-Fi firmware"
if [ -n "${FW_DIR:-}" ]; then
    cp "$FW_DIR/uno.bin" "$FWD/fw_bcm4329.bin"; cp "$FW_DIR/uno.txt" "$FWD/nvram.base"
else
    D=$(iosh 'for d in /usr/share/firmware/wifi/4329c0 /usr/share/firmware/wifi/4329b1 /usr/share/firmware/wifi/4329*; do [ -f "$d/uno.bin" ] && [ -f "$d/uno.txt" ] && { echo "$d"; break; }; done' | tr -d '\r')
    [ -n "$D" ] || die "no BCM4329 firmware (uno.bin/uno.txt) under /usr/share/firmware/wifi on the phone"
    iosh "cat '$D/uno.bin'" > "$FWD/fw_bcm4329.bin"
    iosh "cat '$D/uno.txt'" > "$FWD/nvram.base"
    info "copied from iOS: $D/uno.bin ($(stat -c %s "$FWD/fw_bcm4329.bin") bytes) + uno.txt"
fi
if [ "$(sha256sum < "$FWD/fw_bcm4329.bin" | cut -d' ' -f1)" = "$FW_SHA_TESTED" ]; then
    info "firmware 4.221.90.5: the tested version"
else
    warn "this Wi-Fi firmware is not the tested 4.221.90.5 build: Wi-Fi may not work. Everything else will."
fi
grep -v '^macaddr=' "$FWD/nvram.base" > "$FWD/nvram.txt"
[ -z "$(tail -c1 "$FWD/nvram.txt")" ] || echo >> "$FWD/nvram.txt"
echo "macaddr=$MAC" >> "$FWD/nvram.txt"
[ "$MAC" = "$PLACEHOLDER_MAC" ] && info "Wi-Fi MAC: placeholder $MAC" || info "Wi-Fi MAC: the phone's own (kept only in $WORK and on the phone)"
fr sh -c "mkdir -p '$A/system/etc/firmware' && chown 0:0 '$A/system/etc/firmware' &&
    chmod 755 '$A/system/etc/firmware' &&
    cp '$FWD/fw_bcm4329.bin' '$FWD/nvram.txt' '$A/system/etc/firmware/' &&
    chown 0:0 '$A/system/etc/firmware/'* && chmod 644 '$A/system/etc/firmware/'*"

# ---- Bluetooth patch (BCM43291A0) from the phone's iOS ---------------------------------------------
# iOS 6.1.3 BlueTool carries the patch for this phone's chip (BCM4329C0 ROM, 37.4 MHz clock) at a fixed
# offset; without it the radio finds nothing. Android's libbt-vendor loads /etc/firmware/BCM4329C0.hcd.
say "Bluetooth patch"
BT_OFF=$((0x70a59)) BT_LEN=17062
BT_SHA=92719ab538313a07aa76ebdd7c11ddef25bc22ee7b4de0567ab0c6697680d4e4   # BCM43291A0_003.001.013.0220.0221
BTD=$WORK/bt-fw; mkdir -p "$BTD"; rm -f "$BTD/BlueTool" "$BTD/BCM4329C0.hcd"
if [ -n "${FW_DIR:-}" ]; then
    [ -f "$FW_DIR/BlueTool" ] && cp "$FW_DIR/BlueTool" "$BTD/BlueTool"
else
    iosh "cat /usr/sbin/BlueTool" > "$BTD/BlueTool" 2>/dev/null || rm -f "$BTD/BlueTool"
fi
if [ -s "$BTD/BlueTool" ]; then
    dd if="$BTD/BlueTool" of="$BTD/BCM4329C0.hcd" bs=64K iflag=skip_bytes,count_bytes skip=$BT_OFF count=$BT_LEN status=none
    rm -f "$BTD/BlueTool"
fi
if [ -s "$BTD/BCM4329C0.hcd" ] && [ "$(sha256sum < "$BTD/BCM4329C0.hcd" | cut -d' ' -f1)" = "$BT_SHA" ]; then
    fr sh -c "cp '$BTD/BCM4329C0.hcd' '$A/system/etc/firmware/' &&
        chown 0:0 '$A/system/etc/firmware/BCM4329C0.hcd' && chmod 644 '$A/system/etc/firmware/BCM4329C0.hcd'"
    info "patch copied from iOS BlueTool (the tested iOS 6.1.3 version)"
else
    fr rm -f "$A/system/etc/firmware/BCM4329C0.hcd"
    warn "no Bluetooth patch (BlueTool missing or not iOS 6.1.3's): Bluetooth will turn on but find no devices. Everything else will work."
fi
BTADDR=""
if [ "${DRY_RUN:-0}" != 1 ] && [ "${REAL_MAC:-1}" = 1 ]; then
    m=$(ideviceinfo -k BluetoothAddress 2>/dev/null | tr 'A-F' 'a-f' || true)
    [[ "$m" =~ ^([0-9a-f]{2}:){5}[0-9a-f]{2}$ ]] && BTADDR=$m
fi
fr sh -c "sed -i '/^persist.service.bdroid.bdaddr=/d' '$A/root/default.prop'"
if [ -n "$BTADDR" ]; then
    fr sh -c "echo 'persist.service.bdroid.bdaddr=$BTADDR' >> '$A/root/default.prop'"
    info "Bluetooth address: the phone's own (kept only in $WORK and on the phone)"
else
    info "Bluetooth address: Android picks a random one"
fi

# ---- ext4 image of exactly the partition size ---------------------------------------------------
say "Building the ext4 image ($((SIZE / 1024 / 1024)) MiB, about 1-2 minutes)"
IMG=$WORK/linuxdata.img SP=$WORK/linuxdata.t4sp
rm -f "$IMG" "$SP"
# pre-filled with 0xA5: mksparse.py then sends only the blocks mke2fs wrote
head -c "$SIZE" /dev/zero | tr '\0' '\245' > "$IMG"
# ext4 features the phone's kernel and the earlier 3.0 kernel both accept (same as the tested image)
fr mke2fs -q -F -t ext4 -b 4096 -O '^metadata_csum,^metadata_csum_seed,^orphan_file,^64bit,^huge_file' -J size=32 \
    -E lazy_itable_init=0,lazy_journal_init=0,nodiscard -L t4data -d "$ST" "$IMG"
if [ "$OS" = lp51 ]; then             # run-as (debugging apps) gets its rights from a file capability: setuid + setgid
    printf '\x01\x00\x00\x02\xc0\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00' > "$WORK/run-as.cap"
    debugfs -w -R "ea_set -f $WORK/run-as.cap /lp51/system/bin/run-as security.capability" "$IMG" 2>/dev/null
    rm -f "$WORK/run-as.cap"
fi
e2fsck -fn "$IMG" >/dev/null || die "the new ext4 image does not check clean"
python3 -I "$REPO/image/mksparse.py" "$IMG" "$SP"
[ "${KEEP_IMG:-0}" = 1 ] || rm -f "$IMG"

if [ "${DRY_RUN:-0}" = 1 ]; then
    say "DRY_RUN: image built ($SP), nothing sent to a phone."
    exit 0
fi

# ---- write it from iOS ----------------------------------------------------------------------------
say "Ready to write $(os_name "$OS") to the phone's Linux partition ($LINUX_PART)"
info "This ERASES the Linux partition (an older Android and its apps/data, 4.4 or 5.1). iOS is not touched."
ask "Write it now?" || { echo "Stopped: nothing written. ($SP is kept; run this step again.)"; exit 1; }
info "writing (~3 minutes; keep the phone plugged in and awake)..."
iosh "/var/root/mt/t4-sparseput write $LINUX_PART" < "$SP" > "$WORK/write.log" 2>&1 ||
    { cat "$WORK/write.log"; die "writing failed: run ./install.sh flash-image again"; }
tail -1 "$WORK/write.log"
info "verifying..."
iosh "/var/root/mt/t4-sparseput verify $LINUX_PART" < "$SP" > "$WORK/verify.log" 2>&1 ||
    { cat "$WORK/verify.log"; die "verify found differences: run ./install.sh flash-image again"; }
tail -1 "$WORK/verify.log"
iosh 'sync; sync'
rm -f "$SP"
say "$(os_name "$OS") is on the phone. Next: ./install.sh boot-files"

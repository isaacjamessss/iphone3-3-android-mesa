#!/usr/bin/env bash
# build-image.sh [4.4|5.1] (./install.sh image | image51) -- PC only, no phone needed, no sudo.
# 1. downloads Google's official Android SDK system image (armeabi-v7a: 4.4.2 r05 or 5.1.1 r02) and checks it
# 2. 4.4 only (SOUNDS=1, default): downloads Android's ringtones + UI sounds from AOSP (4.0.4, 74 MB; 4.4's SDK image
#    has none, 5.1's has them)
# 3. builds the tree that becomes the phone's "Linux" partition in $WORK/stage (one Android at a time):
#        OS                      "kk44gpu" (4.4) or "lp51" (5.1): which Android the boot ramdisk starts = the folder's name
#        <OS>/root/              Android's / (Google's ramdisk + our init files, props, /t4 overlay)
#        <OS>/system/            Google's /system minus emulator parts + our GPU/HAL files
#        <OS>/data/              empty /data
#        <OS>/GPU                flag: load the SGX535 GPU driver
#    File owners are recorded by fakeroot ($WORK/fakeroot.state), so no sudo is needed.
# The Wi-Fi firmware and the ext4 image itself are added by ./install.sh flash-image (they need the phone).
set -euo pipefail
. "$(dirname "$0")/lib.sh"
for t in curl unzip sha256sum debugfs cpio gzip patch fakeroot; do need "$t" "see ./install.sh check"; done

python3 -c 'import cryptography' 2>/dev/null || die "python3 'cryptography' is missing (python3-cryptography)"
case "${1:-4.4}" in
    4.4) V=4.4.2 URL=$SDK_URL   SHA=$SDK_SHA256   Z=${SDK_ZIP:-}   SDK=$WORK/sdk19 ;;
    5.1) V=5.1.1 URL=$SDK51_URL SHA=$SDK51_SHA256 Z=${SDK51_ZIP:-} SDK=$WORK/sdk22 ;;
    *)   die "build-image.sh: 4.4 or 5.1" ;;
esac

DL=$WORK/download; mkdir -p "$DL"
sha() { sha256sum < "$1" | cut -d' ' -f1; }
if [ -n "$Z" ]; then
    [ -f "$Z" ] || die "$Z: no such file"
else
    Z=$DL/$(basename "$URL")
    if [ ! -f "$Z" ] || [ "$(sha "$Z")" != "$SHA" ]; then
        say "Downloading Google's Android $V SDK system image from dl.google.com"
        curl -#fL --retry 3 -C - -o "$Z" "$URL" || curl -#fL --retry 3 -o "$Z" "$URL"
    fi
fi
[ "$(sha "$Z")" = "$SHA" ] || die "$Z: checksum mismatch (incomplete download? delete it and retry)"
info "Android $V SDK image: ok ($Z)"

mkdir -p "$SDK"
if [ ! -f "$SDK/.ok" ]; then
    unzip -o -j -q "$Z" armeabi-v7a/system.img armeabi-v7a/ramdisk.img -d "$SDK"
    touch "$SDK/.ok"
fi

SND=""
if [ "$V" = 4.4.2 ] && [ "${SOUNDS:-1}" = 1 ]; then
    SD=$WORK/sounds
    if [ ! -f "$SD/.ok" ]; then
        say "Downloading Android's ringtones / notification / alarm / UI sounds (AOSP 4.0.4, 74 MB; SOUNDS=0 skips)"
        rm -rf "$SD"; mkdir -p "$SD/src"
        if curl -#fL --retry 3 -o "$DL/sounds.tar.gz" "$SOUNDS_URL" && tar xzf "$DL/sounds.tar.gz" -C "$SD/src"; then
            ok=1
            while IFS=: read -r s d h; do
                case "$s" in ''|'#'*) continue ;; esac
                if [ "$(sha256sum < "$SD/src/$s" 2>/dev/null | cut -d' ' -f1)" = "$h" ]; then
                    mkdir -p "$SD/out/$(dirname "$d")"; cp "$SD/src/$s" "$SD/out/$d"
                else ok=0; warn "sound $s: missing or wrong checksum"; fi
            done < "$REPO/image/sounds-list.txt"
            rm -rf "$SD/src" "$DL/sounds.tar.gz"
            [ "$ok" = 1 ] && touch "$SD/.ok"
        else
            warn "sound download failed: continuing without ringtones (run ./install.sh image again to retry)"
        fi
    fi
    [ -d "$SD/out" ] && SND=$SD/out
fi

say "Building the Android $V tree in $WORK/stage (fakeroot, ~1 min)"
rm -f "$FR_STATE"
if [ "$V" = 5.1.1 ]; then
    fr bash "$REPO/scripts/stage-tree51.sh" "$SDK/system.img" "$SDK/ramdisk.img" "$WORK/stage"
else
    fr bash "$REPO/scripts/stage-tree.sh" "$SDK/system.img" "$SDK/ramdisk.img" "$WORK/stage" "$SND"
fi
du -sh "$WORK/stage" | awk '{print "   tree: " $1}'
say "Done. Next (phone in iOS, on USB): ./install.sh flash-image"

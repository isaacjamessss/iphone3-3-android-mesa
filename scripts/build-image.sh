#!/usr/bin/env bash
# build-image.sh (./install.sh image) -- PC only, no phone needed, no sudo.
# 1. downloads Google's official Android 4.4.2 SDK system image (armeabi-v7a r05, 153 MB) and checks it
# 2. (SOUNDS=1, default) downloads Android's ringtones + UI sounds from AOSP (4.0.4, 74 MB; the SDK image has none)
# 3. builds the tree that becomes the phone's "Linux" partition in $WORK/stage:
#        OS                      "kk44gpu" (which Android the boot ramdisk starts)
#        kk44gpu/root/           Android's / (Google's KitKat ramdisk + our init.t4.rc, props, /t4 overlay)
#        kk44gpu/system/         Google's KitKat /system minus emulator parts + our GPU/HAL files
#        kk44gpu/data/           empty /data
#        kk44gpu/GPU             flag: load the SGX535 GPU driver
#    File owners are recorded by fakeroot ($WORK/fakeroot.state), so no sudo is needed.
# The Wi-Fi firmware and the ext4 image itself are added by ./install.sh flash-image (they need the phone).
set -euo pipefail
. "$(dirname "$0")/lib.sh"
for t in curl unzip sha256sum debugfs cpio gzip patch fakeroot; do need "$t" "see ./install.sh check"; done

DL=$WORK/download; mkdir -p "$DL"
Z=${SDK_ZIP:-$DL/armeabi-v7a-19_r05.zip}
if [ ! -f "$Z" ] || [ "$(sha256sum < "$Z" | cut -d' ' -f1)" != "$SDK_SHA256" ]; then
    say "Downloading Google's Android 4.4.2 SDK system image (153 MB) from dl.google.com"
    curl -#fL --retry 3 -C - -o "$DL/armeabi-v7a-19_r05.zip" "$SDK_URL" || curl -#fL --retry 3 -o "$DL/armeabi-v7a-19_r05.zip" "$SDK_URL"
    Z=$DL/armeabi-v7a-19_r05.zip
fi
[ "$(sha256sum < "$Z" | cut -d' ' -f1)" = "$SDK_SHA256" ] || die "$Z: checksum mismatch (incomplete download? delete it and retry)"
info "KitKat SDK image: ok ($Z)"

SDK=$WORK/sdk19; mkdir -p "$SDK"
if [ ! -f "$SDK/system.img" ] || [ ! -f "$SDK/ramdisk.img" ]; then
    unzip -o -j -q "$Z" armeabi-v7a/system.img armeabi-v7a/ramdisk.img -d "$SDK"
fi

SND=""
if [ "${SOUNDS:-1}" = 1 ]; then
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

say "Building the Android tree in $WORK/stage (fakeroot, ~1 min)"
rm -f "$FR_STATE"
fr bash "$REPO/scripts/stage-tree.sh" "$SDK/system.img" "$SDK/ramdisk.img" "$WORK/stage" "$SND"
du -sh "$WORK/stage" | awk '{print "   tree: " $1}'
say "Done. Next (phone in iOS, on USB): ./install.sh flash-image"

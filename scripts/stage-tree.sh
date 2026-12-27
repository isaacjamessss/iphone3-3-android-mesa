#!/usr/bin/env bash
# stage-tree.sh SYSTEM.IMG RAMDISK.IMG OUT [SOUNDS_DIR]
# Runs under fakeroot (scripts/build-image.sh): builds OUT = the contents of the phone's "Linux"
# partition from Google's KitKat SDK images plus this repo's files. See build-image.sh.
set -euo pipefail
REPO=$(cd "$(dirname "$0")/.." && pwd)
SYSIMG=$1 RAMDISK=$2 OUT=$3 SNDDIR=${4:-}
A=$REPO/android
[ "$(id -u)" = 0 ] || { echo "stage-tree.sh must run under fakeroot" >&2; exit 1; }

rm -rf "$OUT"; mkdir -p "$OUT/kk44gpu"
echo kk44gpu > "$OUT/OS"                      # boot ramdisk: start /t4/kk44gpu
O=$OUT/kk44gpu
: > "$O/GPU"                                  # boot ramdisk: load the SGX535 GPU driver
mkdir -m 0771 "$O/data"; chown 1000:1000 "$O/data"

# add SRC DST MODE: one file, owned root:root
add() { mkdir -p "$(dirname "$2")"; cp "$1" "$2"; chown 0:0 "$2"; chmod "$3" "$2"; }

# ---------------------------------------------------------------- /system
echo "   /system: Google's KitKat 4.4.2 (SDK image), owners and modes kept"
mkdir "$O/system"
debugfs -R "rdump / $O/system" "$SYSIMG" 2>&1 | grep -v '^debugfs ' || true
[ -f "$O/system/build.prop" ] || { echo "extracting system.img failed" >&2; exit 1; }
grep -q 'ro.build.version.release=4.4.2' "$O/system/build.prop" || { echo "not the 4.4.2 image" >&2; exit 1; }
python3 -I "$REPO/image/fixmodes.py" "$SYSIMG" "$O/system"

n=0
while read -r f; do
    case "$f" in ''|'#'*) continue ;; esac
    for k in ${KEEP_APPS:-}; do case "$f" in app/"$k".*|priv-app/"$k".*) continue 2 ;; esac; done
    rm -f "$O/system/$f" && n=$((n + 1))
done < "$REPO/image/system-remove.txt"
echo "   removed $n emulator/unused files (image/system-remove.txt)"

# our additions: touch + key config, Wi-Fi feature, EGL loader config, GPU (Mesa sgx + EGL wrapper)
for f in $(cd "$A/system" && find . -type f | sed 's|^\./||'); do add "$A/system/$f" "$O/system/$f" 0644; done
for f in $(cd "$A/gpu" && find . -type f | sed 's|^\./||'); do add "$A/gpu/$f" "$O/system/$f" 0644; done
add "$A/t4/gralloc.samsungs5l8930.so" "$O/system/lib/hw/gralloc.samsungs5l8930.so" 0644
for l in lights.apple.so lights.appleipodtouch4g.so; do add "$A/t4/hw/lights.samsungs5l8930.so" "$O/system/lib/hw/$l" 0644; done
add "$A/t4/wifi/wpa_supplicant" "$O/system/bin/wpa_supplicant" 0755   # init.t4.rc binds /t4/wifi's copy over it

# ---------------------------------------------------------------- / (Android root = ramdisk)
echo "   /: Google's KitKat ramdisk + iPhone 4 init files"
mkdir "$O/root"
(cd "$O/root" && gzip -dc "$RAMDISK" | cpio -idm --quiet --no-absolute-filenames)
rm -f "$O/root"/{fstab,init,ueventd}.{goldfish,ranchu}{,.rc}
patch -s -p1 -d "$O/root" < "$A/root/init.rc.patch"
rm -f "$O/root/init.rc.orig"
for f in default.prop fstab.t4 init.t4.rc ueventd.t4.rc; do add "$A/root/$f" "$O/root/$f" 0644; done
mkdir -m 0755 "$O/root/t4ram"
add "$REPO/boot/initrd/lib/firmware/powervr_sgx/sgx535_ukernel.bin" "$O/root/lib/firmware/powervr_sgx/sgx535_ukernel.bin" 0644
chmod 0755 "$O/root/lib" "$O/root/lib/firmware" "$O/root/lib/firmware/powervr_sgx"

# /t4 = the iPhone 4 overlay (init.t4.rc bind-mounts parts of it over /system)
T=$O/root/t4
mkdir -p "$T"; cp -r "$A/t4/." "$T/"
cp "$A/gpu/lib/egl/libEGL_t4sgx.so" "$A/gpu/lib/libEGL_sgxmesa.so" "$A/gpu/lib/libgallium-26.2.5.so" "$T/"
# /t4/hw replaces /system/lib/hw: Google's generic HALs + ours
for h in audio_policy.default.so gralloc.default.so keystore.default.so local_time.default.so; do
    cp "$O/system/lib/hw/$h" "$T/hw/$h"
done
cp "$T/hw/audio.primary.samsungs5l8930.so" "$T/hw/audio.primary.default.so"
cp "$T/hw/lights.samsungs5l8930.so" "$T/hw/lights.apple.so"
cp "$T/hw/lights.samsungs5l8930.so" "$T/hw/lights.appleipodtouch4g.so"
cp "$T/gralloc.samsungs5l8930.so" "$T/hw/gralloc.samsungs5l8930.so"
# kernel modules of boot/zImage-dtb; at boot the ramdisk puts its own copies over them, so a new kernel needs no new image
for f in $(cd "$REPO/boot/initrd/lean" && find . -name '*.ko' | sed 's|^\./||'); do
    mkdir -p "$T/$(dirname "$f")"; cp "$REPO/boot/initrd/lean/$f" "$T/$f"
done
# Google's own APKs with one byte changed each (image/apkedit.py):
# framework-res: emulated shared storage. Belongs to EMULATED_STORAGE_* in init.t4.rc: one without the other = every app aborts
mv "$O/system/framework/framework-res.apk" "$O/fr.apk"
python3 -I "$REPO/image/apkedit.py" kk-framework "$O/fr.apk" "$O/system/framework/framework-res.apk"
rm -f "${O:?}/fr.apk"; chown 0:0 "$O/system/framework/framework-res.apk"; chmod 0644 "$O/system/framework/framework-res.apk"
# Keyguard: the lock-screen clock fits at 320x480; t4-flip.sh binds it over the stock file
python3 -I "$REPO/image/apkedit.py" kk-keyguard "$O/system/priv-app/Keyguard.apk" "$T/Keyguard-t4.apk"
# boot animation: the stock binary, started through /t4/bootanimation.sh with the logical-size shim (libt4bootfix.so)
cp "$O/system/bin/bootanimation" "$T/bootanimation.bin"; chmod 0755 "$T/bootanimation.bin"
# /t4/media-audio replaces /system/media/audio (KitKat's SDK image only has 2 camera sounds)
if [ -n "$SNDDIR" ] && [ -d "$SNDDIR" ]; then
    cp -r "$SNDDIR" "$T/media-audio"
    echo "   sounds: AOSP ringtones, notifications, alarms, UI ($(find "$T/media-audio" -type f | wc -l) files)"
else
    cp -r "$O/system/media/audio" "$T/media-audio"
    echo "   sounds: none added (KitKat's own 2 camera sounds only)"
fi
chown -R 0:0 "$T"
find "$T" -type d -exec chmod 0755 {} +
find "$T" -type f -exec chmod 0644 {} +
for x in busybox peek pmutool t4-buttons audio/t4-beep audio/t4pcmplay wifi/wpa_supplicant wifi/wpa_cli; do chmod 0755 "$T/$x"; done
find "$T" -name '*.sh' -exec chmod 0755 {} +
chown 0:0 "$O/root"; chmod 0755 "$O/root"
echo "   done"

#!/usr/bin/env bash
# stage-tree51.sh SYSTEM.IMG RAMDISK.IMG OUT
# Runs under fakeroot (scripts/build-image.sh 5.1): builds OUT = the contents of the phone's "Linux"
# partition with Android 5.1.1, from Google's SDK images plus lollipop/ and the pieces shared with KitKat (android/).
set -euo pipefail
REPO=$(cd "$(dirname "$0")/.." && pwd)
SYSIMG=$1 RAMDISK=$2 OUT=$3
A=$REPO/android L=$REPO/lollipop
[ "$(id -u)" = 0 ] || { echo "stage-tree51.sh must run under fakeroot" >&2; exit 1; }

rm -rf "${OUT:?}"; mkdir -p "$OUT/lp51"
echo lp51 > "$OUT/OS"                         # boot ramdisk: start /t4/lp51
O=$OUT/lp51
: > "$O/GPU"                                  # boot ramdisk: load the SGX535 GPU driver
mkdir -m 0771 "$O/data"; chown 1000:1000 "$O/data"
S=$O/system R=$O/root T=$O/root/t4

# add SRC DST [MODE] [GROUP]: one file, owned by root
add() { mkdir -p "$(dirname "$2")"; cp "$1" "$2"; chown "0:${4:-0}" "$2"; chmod "${3:-0644}" "$2"; }

# ---------------------------------------------------------------- /system
echo "   /system: Google's Android 5.1.1 (SDK image), owners and modes kept"
mkdir "$S"
debugfs -R "rdump / $S" "$SYSIMG" 2>&1 | grep -v '^debugfs ' || true
[ -f "$S/build.prop" ] || { echo "extracting system.img failed" >&2; exit 1; }
grep -q 'ro.build.version.release=5.1.1' "$S/build.prop" || { echo "not the 5.1.1 image" >&2; exit 1; }
python3 -I "$REPO/image/fixmodes.py" "$SYSIMG" "$S"
n=0
while read -r f; do
    case "$f" in ''|'#'*) continue ;; esac
    for k in ${KEEP_APPS:-}; do case "$f" in app/"$k"|priv-app/"$k") continue 2 ;; esac; done
    [ -e "$S/$f" ] || { echo "system-remove.txt: no $f in the image" >&2; exit 1; }
    rm -rf "${S:?}/${f:?}"; n=$((n + 1))
done < "$L/system-remove.txt"
echo "   removed $n emulator/unused apps (lollipop/system-remove.txt)"

# GPU: only our EGL driver in lib/egl (Android loads the first libEGL_* it finds), Mesa beside it
rm -f "${S:?}"/lib/egl/*.so "${S:?}"/lib/hw/*goldfish* "${S:?}"/lib/hw/*ranchu*
for l in libEGL_sgxmesa libdrm libgallium-26.2.5; do add "$A/gpu/lib/$l.so" "$S/lib/$l.so"; done
for h in lights audio.primary; do add "$A/t4/hw/$h.samsungs5l8930.so" "$S/lib/hw/$h.samsungs5l8930.so"; done
add "$A/system/usr/idc/T4_Multitouch.idc" "$S/usr/idc/T4_Multitouch.idc"
add "$A/system/usr/keylayout/t4-ram-keys.kl" "$S/usr/keylayout/t4-ram-keys.kl"

# Google's framework-res.apk and Settings.apk with small same-size edits (LIGHT=1: keep the white Settings)
mv "$S/framework/framework-res.apk" "$O/fr.apk"; mv "$S/priv-app/Settings/Settings.apk" "$O/se.apk"
python3 -I "$REPO/image/apkedit.py" lp-framework "$O/fr.apk" "$S/framework/framework-res.apk"
python3 -I "$REPO/image/apkedit.py" lp-settings "$O/se.apk" "$S/priv-app/Settings/Settings.apk"
rm -f "${O:?}/fr.apk" "${O:?}/se.apk"
chown 0:0 "$S/framework/framework-res.apk" "$S/priv-app/Settings/Settings.apk"
chmod 0644 "$S/framework/framework-res.apk" "$S/priv-app/Settings/Settings.apk"

# our files. The programs in lollipop/system/bin are wrappers: dex2oat calls Google's (kept as dex2oat.real);
# app_process (a link in Google's image) starts app_process32 with libt4wpa.so; iptables/ip6tables do nothing
mv "$S/bin/dex2oat" "$S/bin/dex2oat.real"
rm -f "${S:?}"/bin/{app_process,iptables,ip6tables}
for f in $(cd "$L/system" && find . -type f | sed 's|^\./||'); do
    case "$f" in bin/*) add "$L/system/$f" "$S/$f" 0755 2000 ;; *) add "$L/system/$f" "$S/$f" ;; esac
done
add "$A/t4/wifi/wpa_supplicant" "$S/bin/wpa_supplicant" 0755 2000
for d in app/Bluetooth etc/bluetooth etc/wifi vendor vendor/lib; do chown 0:0 "$S/$d"; chmod 0755 "$S/$d"; done

# ---------------------------------------------------------------- / (Android root = ramdisk)
echo "   /: Google's 5.1.1 ramdisk + iPhone 4 init files"
mkdir "$R"
(cd "$R" && gzip -dc "$RAMDISK" | cpio -idm --quiet --no-absolute-filenames)
rm -f "${R:?}"/{fstab,init,ueventd}.{goldfish,ranchu}{,.rc}
python3 -I - "$R/init.rc" <<'EOF'
import re, sys
p = sys.argv[1]; s = open(p).read()
def once(old, new):
    global s
    if s.count(old) != 1: sys.exit(f"init.rc: expected exactly one {old!r}")
    s = s.replace(old, new)
once("    mount rootfs rootfs / ro remount\n", "    # (not here: / is on the phone's ext4 partition, and so is /data)\n")
# this kernel has no memory cgroups and no lowmemorykiller: lmkd may stop without taking the phone down
b = re.search(r"service lmkd /system/bin/lmkd\n(?:    .*\n)+", s).group(0)
once(b, b.replace("    critical\n", "    oneshot\n"))
open(p, "w").write(s)
EOF
for f in init.samsungs5l8930.rc fstab.samsungs5l8930 ueventd.samsungs5l8930.rc; do add "$L/root/$f" "$R/$f"; done
chmod 0750 "$R/init.samsungs5l8930.rc"
sed -i 's/^ro.secure=1/ro.secure=0/' "$R/default.prop"; cat "$L/root/default.prop.add" >> "$R/default.prop"
for d in t4ram t4 storage acct mnt cache config oem; do mkdir -p -m 0755 "$R/$d"; done

# ---------------------------------------------------------------- /t4 (programs, scripts, kernel modules)
for f in busybox pmutool peek t4-backlight.sh t4-battery.sh a4-1ghz.sh t4-flip.sh t4-zram.sh t4-bt.sh; do add "$A/t4/$f" "$T/$f" 0755; done
for f in t4-audio-ctl.sh t4-audio-route.sh; do add "$A/t4/audio/$f" "$T/audio/$f" 0755; done
for f in t4-wifi-load.sh wpa_cli; do add "$A/t4/wifi/$f" "$T/wifi/$f" 0755; done
for f in $(cd "$L/t4" && find . -type f | sed 's|^\./||'); do add "$L/t4/$f" "$T/$f" 0755; done
# the modules of boot/zImage-dtb; at boot the ramdisk puts its own copies over them, so a new kernel needs no new image
for f in $(cd "$REPO/boot/initrd/lean" && find . -name '*.ko' | sed 's|^\./||'); do add "$REPO/boot/initrd/lean/$f" "$T/$f"; done
: > "$T/oc-1000"; : > "$T/zram-on"            # 1 GHz, compressed swap (delete the file = off)
find "$T" -type d -exec chmod 0755 {} + -exec chown 0:0 {} +
chown 0:0 "$T/oc-1000" "$T/zram-on" "$R"; chmod 0755 "$R"
echo "   done"

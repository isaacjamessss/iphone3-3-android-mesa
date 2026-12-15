#!/bin/sh
# Offline build of AOSP KitKat wpa_supplicant_8 (+ wpa_cli, libwpa_client.so) for the iPhone 4
# (armv7, Android 4.4 API 19, mainline brcmfmac/nl80211). Sources stay pristine in
# ../../src/aosp-kk; they are copied to ./build and compiled there.
set -eu
HERE=$(cd "$(dirname "$0")" && pwd)
SRC=${SRC:-$HERE/../../src/aosp-kk}
NDK=${NDK:-$HOME/Android/android-ndk-r23c}
TC=$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin
CC="$TC/armv7a-linux-androideabi19-clang"
AR=$TC/llvm-ar
STRIP=$TC/llvm-strip
B=$HERE/build
O=$HERE/out
JOBS=$(nproc)

rm -rf "$B"; mkdir -p "$B" "$O"
cp -a "$SRC/wpa_supplicant_8" "$B/"
rm -rf "$B/wpa_supplicant_8/.git"

# libnl_2 (KK system/core/libnl_2) + KK libnl-headers -> static libnl.a (libnl-genl.a empty)
NLB=$B/libnl
mkdir -p "$NLB/obj"
for f in attr.c cache.c genl/genl.c genl/family.c handlers.c msg.c netlink.c object.c socket.c dbg.c; do
	$CC -c -O2 -fPIC -fvisibility=hidden -w -I"$SRC/libnl-headers" \
		"$SRC/core/libnl_2/$f" -o "$NLB/obj/$(echo $f | tr / _).o"
done
$AR rcs "$NLB/libnl.a" "$NLB"/obj/*.o
$AR rcs "$NLB/libnl-genl.a"

SHIM=$HERE/shim
# COMMON: escaped for make recipes; CDIRECT: same flags for direct compiler calls
COMMON="-DANDROID -DCONFIG_ANDROID_LOG -DANDROID_LOG_NAME=\\\"wpa_supplicant\\\" \
-DWPA_IGNORE_CONFIG_ERRORS -DVERSION_STR_POSTFIX=\\\"-4.4.4\\\" -DCONFIG_NO_ROAMING \
-DCONFIG_CTRL_IFACE_CLIENT_DIR=\\\"/data/misc/wifi/sockets\\\" \
-DCONFIG_CTRL_IFACE_DIR=\\\"/data/system/wpa_supplicant\\\" -DWPA_UNICODE_SSID \
-I$SHIM/include -I$SRC/libnl-headers -Os -fPIE -ffunction-sections -fdata-sections -Wno-everything"
CDIRECT=$(printf %s "$COMMON" | sed 's/\\"/"/g')

$CC -c -fPIC $CDIRECT "$SHIM/android_shim.c" -o "$B/android_shim.o"
$CC -c $CDIRECT -I"$B/wpa_supplicant_8/src/utils" "$SHIM/driver_cmd_stub.c" -o "$B/driver_cmd_stub.o"

W=$B/wpa_supplicant_8/wpa_supplicant
cp "$HERE/kk.config" "$W/.config"
# passed via the environment (not make arguments) so the Makefile's "CFLAGS +=" still apply
CC="$CC" CFLAGS="-MMD $COMMON" LDFLAGS="-pie -Wl,--gc-sections -L$NLB" \
EXTRALIBS="$B/android_shim.o $B/driver_cmd_stub.o -llog" LIBS_c="$B/android_shim.o -llog" \
	make -C "$W" -j"$JOBS" V=1 wpa_supplicant wpa_cli

# libwpa_client.so (KK framework/libhardware_legacy side of the control socket)
$CC -shared -fPIC -Wl,-soname,libwpa_client.so -Wl,--gc-sections $CDIRECT -DCONFIG_CTRL_IFACE \
	-DCONFIG_CTRL_IFACE_UNIX -I"$B/wpa_supplicant_8/src" -I"$B/wpa_supplicant_8/src/utils" \
	"$B/wpa_supplicant_8/src/common/wpa_ctrl.c" "$B/wpa_supplicant_8/src/utils/os_unix.c" \
	"$SHIM/android_shim.c" -o "$B/libwpa_client.so" -llog

cp "$W/wpa_supplicant" "$W/wpa_cli" "$B/libwpa_client.so" "$O/"
$STRIP --strip-unneeded "$O/wpa_supplicant" "$O/wpa_cli" "$O/libwpa_client.so"
file "$O"/*

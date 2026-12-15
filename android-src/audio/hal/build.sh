#!/bin/sh
# Build the KitKat (API 19) audio HAL with NDK r23c -> out/system/lib/hw/audio.primary.{samsungs5l8930,default}.so
# (ro.hardware on mainline = "samsungs5l8930" from /proc/cpuinfo "Samsung S5L8930"; .default = fallback name).
set -e; cd "$(dirname "$0")"
N=${NDK:-$HOME/Android/android-ndk-r23c}/toolchains/llvm/prebuilt/linux-x86_64/bin
CC=$N/armv7a-linux-androideabi19-clang
CF="-O2 -fPIC -shared -mcpu=cortex-a8 -fvisibility=hidden -Wall -Wextra -Wno-unused-parameter -I../../gralloc/aosp-include"
rm -rf out; mkdir -p out/system/lib/hw
$CC $CF -o out/system/lib/hw/audio.primary.samsungs5l8930.so audio_hw_t4kk.c -ldl -llog -Wl,-soname,audio.primary.samsungs5l8930.so
$N/llvm-strip --strip-unneeded out/system/lib/hw/audio.primary.samsungs5l8930.so
cp out/system/lib/hw/audio.primary.samsungs5l8930.so out/system/lib/hw/audio.primary.default.so
ls -la out/system/lib/hw

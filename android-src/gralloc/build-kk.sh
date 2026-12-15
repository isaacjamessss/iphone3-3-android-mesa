#!/bin/sh
# Build gralloc.samsungs5l8930.so for KitKat 4.4 (KK bionic: no mmap64 -> plain mmap; DRM map offsets fit
# 32 bits) with AOSP's prebuilt arm-eabi-4.8 gcc, linked against KitKat's own libc/liblog/libcutils.
#   CC   = arm-eabi-gcc from https://android.googlesource.com/platform/prebuilts/gcc/linux-x86/arm/arm-eabi-4.8
#   KK_LIB = a KitKat /system/lib (default: the one ./install.sh image extracted into work/stage)
set -e; cd "$(dirname "$0")"
CC=${CC:-arm-eabi-gcc}
L=${KK_LIB:-../../work/stage/kk44gpu/system/lib}
CF="-std=gnu99 -nostdinc -isystem $($CC -print-file-name=include) -O2 -fPIC -shared -nostdlib -march=armv7-a -mfloat-abi=softfp -mthumb -ffreestanding -fno-builtin-malloc -Wall -Ilibc-stub -Iaosp-include -DT4_KK"
$CC $CF -Wl,--hash-style=sysv -Wl,-soname,gralloc.samsungs5l8930.so -o gralloc.samsungs5l8930.so gralloc_t4.c \
    $L/libc.so $L/liblog.so $L/libcutils.so -lgcc
ls -la gralloc.samsungs5l8930.so   # ship it as ../../android/t4/gralloc.samsungs5l8930.so

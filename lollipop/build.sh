#!/usr/bin/env bash
# lollipop/build.sh -- rebuild our Android 5.1 binaries (the prebuilt ones in t4/ and system/) into lollipop/out/.
#   NDK30  a current NDK (the shipped files: r30, 30.0.16248370), default ~/Android/Sdk/ndk/<newest>
#   CC48   AOSP's arm-eabi-gcc 4.8 for gralloc (see ../android-src/gralloc/build-kk.sh); without it gralloc is skipped
#   LP_LIB a 5.1 /system/lib to link gralloc against (default: the one ./install.sh image51 extracted)
set -euo pipefail; cd "$(dirname "$0")"; A=../android-src; O=out; mkdir -p $O
NDK30=${NDK30:-$(ls -d "$HOME"/Android/Sdk/ndk/* 2>/dev/null | sort -V | tail -1)}
N=$NDK30/toolchains/llvm/prebuilt/linux-x86_64/bin; [ -x "$N/clang" ] || { echo "no NDK: set NDK30=/path"; exit 1; }
# 5.1's linker wants: 4 KB pages, sysv hash, no packed relocations
LD="-Wl,-z,max-page-size=4096 -Wl,--pack-dyn-relocs=none -Wl,--hash-style=sysv"
exe() { $N/clang --target=armv7a-linux-androideabi21 -O2 -Wall -pie -fPIE $LD -o $O/$1 $2 "${@:3}"; $N/llvm-strip $O/$1; }
exe t4-buttons $A/buttons/t4-buttons.c
exe t4-jack $A/jack/t4-jack.c
exe t4-ntp src/t4-ntp.c
exe t4-beep $A/audio/tools/t4-beep.c -D_FILE_OFFSET_BITS=64 -mcpu=cortex-a8 -w -lm
$N/clang --target=armv7a-linux-androideabi21 -shared -fPIC -O2 -Wall -fvisibility=hidden $LD -Wl,-soname,libt4wpa.so -o $O/libt4wpa.so src/wpactl.c; $N/llvm-strip $O/libt4wpa.so
CF="--target=armv7a-linux-androideabi22 -O2 -fPIC -shared -mcpu=cortex-a8 -fvisibility=hidden -Wall -Wno-unused-function -I$A/gralloc/aosp-include"
E=$A/egl-wrapper
$N/clang $CF -o $O/libEGL_t4sgx.so $E/egl_t4sgx.c -ldl -llog -Wl,-soname,libEGL_t4sgx.so
for g in v2 v1_CM; do $N/clang $CF -o $O/libGLES${g}_t4sgx.so $E/gles_t4sgx.c -ldl -Wl,-soname,libGLES${g}_t4sgx.so; done
CC48=${CC48:-$(command -v arm-eabi-gcc || true)}; L=${LP_LIB:-../work/stage/lp51/system/lib}
if [ -n "$CC48" ] && [ -f "$L/libc.so" ]; then
    I=$($CC48 -print-file-name=include); G=$A/gralloc
    $CC48 -std=gnu99 -nostdinc -isystem "$I" -O2 -fPIC -shared -nostdlib -march=armv7-a -mfloat-abi=softfp -mthumb \
        -ffreestanding -fno-builtin-malloc -Wall -I$G/libc-stub -I$G/aosp-include \
        -Wl,--hash-style=sysv -Wl,-soname,gralloc.samsungs5l8930.so -o $O/gralloc.samsungs5l8930.so src/gralloc_t4.c \
        "$L/libc.so" "$L/liblog.so" "$L/libcutils.so" -lgcc
else echo "gralloc skipped (set CC48 and LP_LIB)"; fi
ls -la $O

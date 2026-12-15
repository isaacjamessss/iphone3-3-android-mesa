#!/bin/sh
# t4pcmplay for KitKat (API 19 PIE, dynamic: uses the phone's libtinyalsa.so via dlopen)
set -e; cd "$(dirname "$0")"
N=${NDK:-$HOME/Android/android-ndk-r23c}/toolchains/llvm/prebuilt/linux-x86_64/bin
$N/armv7a-linux-androideabi19-clang -O2 -mcpu=cortex-a8 -fPIE -pie -Wall -o t4pcmplay t4pcmplay.c -ldl -lm
$N/llvm-strip t4pcmplay; ls -la t4pcmplay

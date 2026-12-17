#!/usr/bin/env bash
# build.sh -- audio.a2dp.default.so (A2DP volume boost wrapper, see a2dpgain.c) with Android NDK r23c, API 19.
# Output next to this script; the shipped copy is android/t4/hw/audio.a2dp.default.so.
set -euo pipefail
cd "$(dirname "$0")"
NDK=${NDK:-$HOME/Android/android-ndk-r23c}
"$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin/armv7a-linux-androideabi19-clang" -O2 -shared -fPIC \
    -fvisibility=hidden -o audio.a2dp.default.so a2dpgain.c -ldl -llog

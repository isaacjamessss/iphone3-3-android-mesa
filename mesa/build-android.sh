#!/usr/bin/env bash
# build-android.sh -- rebuild the Android (KitKat, API 19, armv7) Mesa that runs the SGX535:
#   libgallium-26.2.5.so (sgx gallium driver + its compiler), libEGL_sgxmesa.so, libdrm.so
# from the official Mesa 26.2.5 release + mesa-26.2.5-sgx.patch, with the Android NDK r23c.
# Built like the shipped library: Thumb-2 at -O2, with the functions the phone runs most (hot-order.txt, from
# profiles of games on the phone, hottest first) next to each other. The A4's 32 KB instruction cache likes that:
# 369 -> 317 us of CPU per draw against ARM code at -O3 (docs/PERF-2026-12-23.md). OPT=3 THUMB=0: the old way.
# Output (stripped): build/out/ ; copy into ../android/gpu/lib/ to ship them, or push one to a running
# phone with ../gltests/scripts/libdeploy.sh (see DEVELOPERS.md).
#
# Needs: NDK r23c (NDK=/path, default ~/Android/android-ndk-r23c), python3 with meson (>= 1.4), mako,
# pyyaml, packaging (e.g. python3 -m venv v && v/bin/pip install meson mako pyyaml packaging; put v/bin
# first in PATH), ninja, curl, patch. About 5 minutes on a desktop PC.
set -euo pipefail
H=$(cd "$(dirname "$0")" && pwd)
B=${BUILD:-$H/build}
NDK=${NDK:-$HOME/Android/android-ndk-r23c}
T=$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin
V=26.2.5
SHA=794b3d1729075dae7ebd47c7283b7ca0cdb5dec668f7f11cc0a5d82f6138a0a5
[ -x "$T/armv7a-linux-androideabi19-clang" ] || { echo "NDK r23c not found: set NDK=/path/to/android-ndk-r23c"; exit 1; }
mkdir -p "$B"; cd "$B"

[ -f mesa-$V.tar.xz ] || curl -fL -o mesa-$V.tar.xz https://archive.mesa3d.org/mesa-$V.tar.xz
[ "$(sha256sum < mesa-$V.tar.xz | cut -d' ' -f1)" = "$SHA" ] || { echo "mesa-$V.tar.xz: bad checksum"; exit 1; }
# libdrm 2.4.133 (Mesa's wrap) is unpacked here first so it gets the same compat include
DRM=libdrm-2.4.133
DRM_SHA=fc68f9d0ba2ea63c9432a299e14fea09fad7a8a66e8039fcd7802ca59f77b4f5
[ -f $DRM.tar.xz ] || curl -fL -o $DRM.tar.xz https://dri.freedesktop.org/libdrm/$DRM.tar.xz
[ "$(sha256sum < $DRM.tar.xz | cut -d' ' -f1)" = "$DRM_SHA" ] || { echo "$DRM.tar.xz: bad checksum"; exit 1; }
if [ ! -f mesa-$V/.t4-patched ]; then
    rm -rf mesa-$V; tar xf mesa-$V.tar.xz
    patch -s -d mesa-$V -p1 < "$H/mesa-$V-sgx.patch"
    tar xf $DRM.tar.xz -C mesa-$V/subprojects
    python3 - mesa-$V/subprojects/$DRM/meson.build <<'PY'
import sys
p = sys.argv[1]; t = open(p).read()
anchor = "patch_ver = meson.project_version()"
assert t.count(anchor) == 1
t = t.replace(anchor, "# t4: bionic gaps below API 26 (KitKat = 19)\nif host_machine.system() == 'android'\n"
              "  add_project_arguments('-include', meson.project_source_root() / 't4compat.h', language : ['c', 'cpp'])\n"
              "endif\n\n" + anchor)
open(p, "w").write(t)
PY
    cp "$H/android19/compat/t4compat.h" mesa-$V/
    cp "$H/android19/compat/t4compat.h" mesa-$V/subprojects/$DRM/
    touch mesa-$V/.t4-patched
fi

# bionic API 19 gaps (open_memstream, pthread_barrier, ...): force-included header + one object
CC="$T/armv7a-linux-androideabi19-clang"
"$CC" -O2 -fPIC -mcpu=cortex-a8 -mfpu=neon -c "$H/android19/compat/t4compat.c" -o t4compat.o
TH=", '-mthumb'"; [ "${THUMB:-1}" = 1 ] || TH=""
ORDER="'-Wl,--symbol-ordering-file=$H/hot-order.txt', '-Wl,--no-warn-symbol-ordering'"
cat > cross.ini <<EOF
[binaries]
c = '$CC'
cpp = '$T/armv7a-linux-androideabi19-clang++'
ar = '$T/llvm-ar'
ranlib = '$T/llvm-ranlib'
strip = '$T/llvm-strip'
pkg-config = 'pkg-config'

[built-in options]
c_args = ['-mcpu=cortex-a8', '-mfpu=neon'$TH]
c_link_args = ['$B/t4compat.o', '-llog', $ORDER$TH]
cpp_args = ['-mcpu=cortex-a8', '-mfpu=neon'$TH]
cpp_link_args = ['-static-libstdc++', '$B/t4compat.o', '-llog', $ORDER$TH]

[properties]
pkg_config_libdir = ['/nonexistent']

[host_machine]
system = 'android'
cpu_family = 'arm'
cpu = 'armv7'
endian = 'little'
EOF

[ -d android19/meson-info ] || meson setup android19 mesa-$V --cross-file cross.ini --buildtype=release -Doptimization=${OPT:-2} \
  --prefix=/system --libdir=lib \
  -Dplatforms= -Degl-native-platform=surfaceless -Dglx=disabled -Dgallium-drivers=sgx -Dvulkan-drivers= \
  -Dopengl=false -Dglvnd=disabled -Dgles1=enabled -Dgles2=enabled -Degl=enabled -Dgbm=disabled -Dllvm=disabled \
  -Dxmlconfig=disabled -Dexpat=disabled -Dzstd=disabled -Dzlib=disabled -Dshader-cache=disabled -Dvalgrind=disabled \
  -Dlibunwind=disabled -Dlmsensors=disabled -Dallow-fallback-for=libdrm -Dlibdrm:tests=false \
  -Dandroid-libbacktrace=disabled -Dplatform-sdk-version=25 -Degl-lib-suffix=_sgxmesa
ninja -C android19

mkdir -p out
for f in android19/src/gallium/targets/dri/libgallium-$V.so android19/src/egl/libEGL_sgxmesa.so \
         android19/subprojects/libdrm-*/libdrm.so; do
    "$T/llvm-strip" --strip-all -o "out/$(basename "$f")" "$f"
done
ls -la out

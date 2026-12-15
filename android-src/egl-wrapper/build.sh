#!/bin/sh
# Build the KitKat EGL/GLES wrapper (libEGL_t4sgx.so + libGLESv{2,1_CM}_t4sgx.so, API 19, NDK r23c) and
# collect the Mesa libraries from ../../mesa/build-android.sh next to it, in the /system layout:
#   out19/system/lib/egl/{libEGL_t4sgx.so,libGLESv2_t4sgx.so,libGLESv1_CM_t4sgx.so,egl.cfg}
#   out19/system/lib/{libEGL_sgxmesa.so,libgallium-26.2.5.so,libdrm.so}
# To ship: copy into ../../android/gpu/lib/ (same layout).
set -e; cd "$(dirname "$0")"
N=${NDK:-$HOME/Android/android-ndk-r23c}/toolchains/llvm/prebuilt/linux-x86_64/bin
CC="$N/armv7a-linux-androideabi19-clang"
M=${MESA_OUT:-../../mesa/build/out}
O=out19
CF="-O2 -fPIC -shared -mcpu=cortex-a8 -fvisibility=hidden -Wall -Wno-unused-function -I../gralloc/aosp-include"
rm -rf $O; mkdir -p $O/system/lib/egl
$CC $CF -o $O/system/lib/egl/libEGL_t4sgx.so egl_t4sgx.c -ldl -llog -Wl,-soname,libEGL_t4sgx.so
$CC $CF -o $O/system/lib/egl/libGLESv2_t4sgx.so gles_t4sgx.c -ldl -Wl,-soname,libGLESv2_t4sgx.so
$CC $CF -o $O/system/lib/egl/libGLESv1_CM_t4sgx.so gles_t4sgx.c -ldl -Wl,-soname,libGLESv1_CM_t4sgx.so
[ -d "$M" ] && cp $M/libEGL_sgxmesa.so $M/libgallium-26.2.5.so $M/libdrm.so $O/system/lib/
$N/llvm-strip --strip-unneeded $O/system/lib/egl/*.so
# Android 4.4+ ignores egl.cfg: it loads the first libGLES_*.so in /system/lib/egl (there must be none),
# else the first libEGL_*/libGLESv1_CM_*/libGLESv2_*.so (libGLES_android.so is skipped)
printf '0 0 android\n0 1 t4sgx\n' > $O/system/lib/egl/egl.cfg
ls -la $O/system/lib $O/system/lib/egl

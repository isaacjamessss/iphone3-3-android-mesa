#!/usr/bin/env bash
# build-kernel.sh -- rebuild the phone's kernel (boot/zImage-dtb) and modules from source:
# Linux 7.3.6 from kernel.org + linux-7.3.6-iphone4.patch (the S5L8930/A4 platform port forward-ported
# to 7.3, plus our drivers: t4nand, powervr_sgx, snd-t4audio, sdhci-t4, brcmfmac BCM4329 fixes,
# Android binder/ashmem/logger bits) + config (= the shipped kernel's .config, HZ=100, non-debug).
#
# Needs: clang + lld + llvm (the shipped kernel was built with LLVM=1, clang 23), make, bc, flex,
# bison, libelf/openssl headers (the usual kernel build deps). About 10 minutes.
# Output: build/out/zImage-dtb (zImage + s5l8930-apple-n90.dtb appended) and build/out/modules/
# (copy the .ko files over the ones in ../boot/initrd/lib/modules and ../android/t4: see DEVELOPERS.md;
# modules only load on the kernel they were built with).
set -euo pipefail
H=$(cd "$(dirname "$0")" && pwd)
B=${BUILD:-$H/build}
V=7.3.6
mkdir -p "$B"; cd "$B"
[ -f linux-$V.tar.xz ] || curl -fL -o linux-$V.tar.xz https://cdn.kernel.org/pub/linux/kernel/v7.x/linux-$V.tar.xz
[ "$(sha256sum < linux-$V.tar.xz | cut -d' ' -f1)" = 8183d475a76a0faffa92d6cd500af421f589dfd0300a0f1060bb875e11d45723 ] ||
    { echo "linux-$V.tar.xz: bad checksum"; exit 1; }
if [ ! -f linux-$V/.t4-patched ]; then
    rm -rf linux-$V; tar xf linux-$V.tar.xz
    patch -s -d linux-$V -p1 < "$H/linux-$V-iphone4.patch"
    touch linux-$V/.t4-patched
fi
O=$B/obj; mkdir -p "$O"
cp "$H/config" "$O/.config"
M="make -C linux-$V O=$O ARCH=arm LLVM=1 -j$(nproc)"
$M olddefconfig
$M zImage dtbs modules
# t4flip (zero-copy scanout helper) and t4bt (Bluetooth uart3 + reset pins) are built out of tree
for m in t4flip t4bt; do
    rm -rf "$B/$m"; cp -r "$H/out-of-tree/$m" "$B/$m"
    make -C "$O" M="$B/$m" ARCH=arm LLVM=1 modules
done
mkdir -p out/modules
cat "$O/arch/arm/boot/zImage" "$O/arch/arm/boot/dts/samsung/s5l8930-apple-n90.dtb" > out/zImage-dtb
find "$O" "$B/t4flip" "$B/t4bt" -name '*.ko' -exec cp {} out/modules/ \;
llvm-strip --strip-debug out/modules/*.ko
ls -la out/zImage-dtb; ls out/modules | head -50

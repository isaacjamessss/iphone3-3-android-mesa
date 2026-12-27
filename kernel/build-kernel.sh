#!/usr/bin/env bash
# build-kernel.sh -- rebuild the phone's kernel (boot/zImage-dtb) and modules from source:
# Linux 7.3.6 from kernel.org + linux-7.3.6-iphone4.patch (the S5L8930/A4 platform port forward-ported
# to 7.3 incl. switching the L2 cache on, our drivers: t4nand, powervr_sgx, snd-t4audio, sdhci-t4,
# brcmfmac BCM4329 fixes, Android binder/ashmem/logger bits) + config.
# config = the shipped "lean" kernel's full .config; lean.config = the short list it was made from
# (allnoconfig + that list): edit lean.config and run with LEAN=1 to change what is in the kernel.
#
# Needs: clang + lld + llvm (the shipped kernel was built with LLVM=1, clang 23), make, bc, flex,
# bison, libelf/openssl headers (the usual kernel build deps). About 5 minutes.
#
# Output: build/out/zImage-dtb (zImage + s5l8930-apple-n90.dtb appended)  -> ../boot/zImage-dtb
#         build/out/initrd/  the modules in the folders they have in ../boot/initrd:
#            lib/modules/{logger,squashfs,t4nand}.ko and lib/modules/sgx/*.ko   loaded by the initrd
#            lean/**/*.ko   loaded later by Android as /t4/**/*.ko (the initrd binds them there)
# Install both with INSTALL=1 (copies them into ../boot), then ./install.sh boot-files. Kernel and
# modules always go together: a module only loads on the kernel it was built with.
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
M="make -C linux-$V O=$O ARCH=arm LLVM=1 -j$(nproc)"
if [ "${LEAN:-0}" = 1 ]; then
    $M KCONFIG_ALLCONFIG="$H/lean.config" allnoconfig
else
    cp "$H/config" "$O/.config"; $M olddefconfig
fi
$M zImage dtbs modules
# out of tree: t4flip (queued zero-copy screen flips), t4bt (Bluetooth uart3 + rfkill), t4battery (power_supply)
for m in t4flip t4bt t4battery; do
    rm -rf "${B:?}/$m"; cp -r "$H/out-of-tree/$m" "$B/$m"; rm -rf "$B/$m/test"
    make -C "$O" M="$B/$m" ARCH=arm LLVM=1 modules
done
cat "$O/arch/arm/boot/zImage" "$O/arch/arm/boot/dts/samsung/s5l8930-apple-n90.dtb" > "$B/zImage-dtb.new"
rm -rf out; mkdir -p out; mv zImage-dtb.new out/zImage-dtb

put() {  # put FOLDER NAME.ko...: find the module in the build, strip it, place it like in ../boot/initrd
    local d=out/initrd/$1 k f; shift; mkdir -p "$d"
    for k in "$@"; do
        f=$k; [ "$k" != t4flip-async.ko ] || f=t4flip.ko      # its name on the phone
        f=$(find "$O" "$B/t4flip" "$B/t4bt" "$B/t4battery" -name "$f" | head -1)
        [ -n "$f" ] || { echo "module $k was not built"; exit 1; }
        llvm-strip --strip-debug -o "$d/$k" "$f"
    done
}
put lib/modules      logger.ko squashfs.ko t4nand.ko
put lib/modules/sgx  drm_exec.ko drm_gpuvm.ko gpu-sched.ko powervr_sgx.ko
put lean             t4flip-async.ko t4bt.ko t4battery.ko fuse.ko
put lean/audio       snd-t4audio.ko
put lean/wifi        brcmutil.ko cfg80211.ko brcmfmac.ko brcmfmac-wcc.ko sdhci-t4.ko
put lean/zram        zsmalloc.ko lz4_compress.ko zram.ko
if [ "${INSTALL:-0}" = 1 ]; then cp out/zImage-dtb "$H/../boot/"; cp -r out/initrd/. "$H/../boot/initrd/"; fi
ls -la out/zImage-dtb; find out/initrd -name '*.ko' | sort

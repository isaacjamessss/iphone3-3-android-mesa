#!/bin/sh
# build.sh: cross-build the gltests for the phone (armv7 musl, PIE) against the Mesa armv7 install
set -e
cd "$(dirname "$0")"
M=../src/powervr_sgx-up/build/mesa
T=$(ls -d $M/mesa-*/ | head -1)
L=$M/armv7/install/usr/lib
mkdir -p bin
for t in ${*:-glsuite}; do
	zig cc -target arm-linux-musleabihf -mcpu=cortex_a8 -O2 -fPIE -pie -I$T/include -o bin/$t $t.c -L$L -lEGL -lGLESv2 -lm
done
ls -la bin

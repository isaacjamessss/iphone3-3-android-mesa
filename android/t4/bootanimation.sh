#!/system/bin/sh
# /system/bin/bootanimation (bind mount, 2026-12-15): the real binary with the logical-size shim
export LD_PRELOAD=/t4/libt4bootfix.so
exec /t4/bootanimation.bin "$@"

# wpa_supplicant_8 (AOSP KitKat) for iPhone 4 KitKat 4.4.2 on mainline 7.3 + brcmfmac

Built 2026-12-14, offline. NOT installed and NOT run on the phone yet (qemu-arm cannot run KK bionic
binaries on this PC: the phone's own /system/bin/toolbox segfaults there too, so there is no host smoke test).

## Output (`out/`, stripped)
```
wpa_supplicant:   ELF 32-bit LSB pie executable, ARM, EABI5 version 1 (SYSV), dynamically linked, interpreter /system/bin/linker, for Android 19, built by NDK r23c (8568313), stripped   (459172 B)
wpa_cli:          ELF 32-bit LSB pie executable, ARM, EABI5 version 1 (SYSV), dynamically linked, interpreter /system/bin/linker, for Android 19, built by NDK r23c (8568313), stripped   (48676 B)
libwpa_client.so: ELF 32-bit LSB shared object, ARM, EABI5 version 1 (SYSV), dynamically linked, for Android 19, built by NDK r23c (8568313), stripped  (11032 B)
```
sha256: wpa_supplicant 22b14ecd…, wpa_cli 5be40325…, libwpa_client.so 14b36278… (`sha256sum out/*`).
Version string: `wpa_supplicant v2.1-devel-4.4.4`.
NEEDED for all three: only `libc.so liblog.so libdl.so` (no libcutils, no OpenSSL, no libnl.so: libnl_2 is static).
Every imported symbol is in API-19 bionic (NDK sysroot). PIE works on 4.4.

## Sources (downloaded to `../../src/aosp-kk/`, pristine; tag `android-4.4.4_r2`)
| repo (android.googlesource.com/platform/...) | commit | how |
|---|---|---|
| external/wpa_supplicant_8 | f62167e88c0c1b9621f2984f1a59ae7d41cf4c88 | `--depth 1` |
| external/libnl-headers | 6c175b087570a8922fcb8d00cd10048801787a3b | `--depth 1` |
| system/core (sparse: `libnl_2`, `include/cutils`) | efbf36f2dad8f083de6f48dbb682461d7cfa9781 | `--depth 1 --filter=blob:none` + sparse-checkout |
| hardware/libhardware_legacy (sparse: `wifi`) | 18fc094c0ed41851be3d746423c6695dd28d48e1 | reference only (wifi.c), not built |

## Build
```
./build.sh          # NDK=~/Android/android-ndk-r23c by default; ~1 min; log in build.log
```
`build.sh` copies wpa_supplicant_8 to `build/` (so the download stays untouched), builds libnl_2's 10 .c files into a
static `libnl.a` (empty `libnl-genl.a`, since KK's libnl_2 holds genl too), then runs the stock
`wpa_supplicant/Makefile` with `kk.config` and `CC=armv7a-linux-androideabi19-clang`, then links libwpa_client.so
(wpa_ctrl.c + os_unix.c, as the AOSP Android.mk does).

### Config (`kk.config`) = AOSP KK `android.config` with `BOARD_WPA_SUPPLICANT_DRIVER := NL80211`, minus TLS/EAP/P2P
`CONFIG_DRIVER_NL80211 CONFIG_LIBNL20 CONFIG_CTRL_IFACE(=unix) CONFIG_BACKEND=file CONFIG_OS=unix CONFIG_ELOOP=eloop
CONFIG_L2_PACKET=linux CONFIG_ANDROID_LOG CONFIG_IEEE80211N CONFIG_NO_ROAMING CONFIG_PEERKEY CONFIG_WPS CONFIG_WPS2
CONFIG_TLS=internal CONFIG_INTERNAL_LIBTOMMATH` (internal crypto, no OpenSSL/keystore).
Off: IEEE 802.1X/EAP (enterprise), P2P, AP, TDLS, Wi-Fi Display. Result: open, WEP, WPA/WPA2-PSK (TKIP/CCMP), WPS.

Extra CFLAGS, same as the AOSP Android.mk: `-DANDROID -DCONFIG_ANDROID_LOG -DANDROID_LOG_NAME="wpa_supplicant"
-DWPA_IGNORE_CONFIG_ERRORS -DVERSION_STR_POSTFIX="-4.4.4" -DCONFIG_NO_ROAMING -DWPA_UNICODE_SSID
-DCONFIG_CTRL_IFACE_CLIENT_DIR="/data/misc/wifi/sockets" -DCONFIG_CTRL_IFACE_DIR="/data/system/wpa_supplicant"`.
`ANDROID_P2P` is not set (AOSP only sets it for BOARD_WLAN_DEVICE bcmdhd/qcwcn/mrvl).

### Shims (`shim/`, instead of the phone's private libcutils / BOARD_WPA_SUPPLICANT_PRIVATE_LIB)
- `include/cutils/sockets.h`: `android_get_control_socket()` (reads `ANDROID_SOCKET_<name>` set by init's
  `socket` line, same inline as KK libcutils) + `socket_local_client_connect()` prototype.
- `android_shim.c`: `socket_local_client_connect()` (KK libcutils semantics; reserved ns = /dev/socket/<name>).
- `include/cutils/properties.h`: `property_get()` on `__system_property_get` (wpa_cli only).
- `include/private/android_filesystem_config.h`: AID_SYSTEM 1000, AID_WIFI 1010, AID_KEYSTORE 1017, AID_INET 3003.
- `driver_cmd_stub.c`: `wpa_driver_nl80211_driver_cmd()` for the framework's `DRIVER ...` commands (mainline
  brcmfmac has no Android private ioctl). `DRIVER MACADDR` -> `Macaddr = xx:..` from SIOCGIFHWADDR; everything else
  (SETSUSPENDMODE, RXFILTER-*, BTCOEX*, COUNTRY, SETBAND, ...) -> `OK`, so it never counts errors and never sends
  `CTRL-EVENT-DRIVER-STATE HANGED` (which would make KK restart Wi-Fi). Also a never-called `p2p_set_country` stub
  (ctrl_iface.c references it unconditionally). Android PNO via private ioctl is only used if the driver lacks
  nl80211 sched_scan AND the framework asks for PNO; KK's background-scan option is off by default.

## Install on KitKat (another session does this; /system is read-only squashfs -> bind mounts from /t4)
Facts from the phone's own image (`nand/images/kk44/sys`, checked offline):
- `/system/bin/wpa_supplicant` is a 525-byte shell wrapper that runs `wpa_supplicant-a4` (0.6.10 wext) -> REPLACE.
- `/system/lib/libwpa_client.so` is ALREADY the wpa_supplicant_8 one (has `@android:` and
  `/data/misc/wifi/sockets/wpa_ctrl_%d-%d`) -> keep it. `out/libwpa_client.so` is only a spare.
- `/system/bin/wpa_cli` exists; `out/wpa_cli` is optional (bind it too if the stock one misbehaves).
- `/system/etc/wifi/wpa_supplicant.conf` exists (`ctrl_interface=DIR=/data/misc/wifi/wpa_supplicant GROUP=1010`).
  Harmless with `-O`, but write `/data/misc/wifi/wpa_supplicant.conf` yourself (below) so it is never copied.
- `android.hardware.wifi.xml` is present, `android.hardware.wifi.direct.xml` is NOT -> the framework calls
  `wifi_start_supplicant(0)` = service **`wpa_supplicant`** (not `p2p_supplicant`). Keep it that way (no P2P built).
- The KK `libhardware_legacy.so` contains no insmod / module strings: it was built without
  `WIFI_DRIVER_MODULE_PATH`, so `wifi_load_driver()` only sets `wlan.driver.status=ok` and
  `is_wifi_driver_loaded()` returns 1 once that prop is ok. Driver loading is a no-op; the modules must be loaded by
  `t4-wifi-load.sh` before the user turns Wi-Fi on (wlan0 must exist when the supplicant starts, or it exits and the
  framework reports failure; toggle again after wlan0 appears).
- Stock KK `init.rc` and the current `init.t4.rc` define no wifi service and do not create /data/system/wpa_supplicant.

Bind mounts (e.g. in an `on post-fs` / `on post-fs-data` block of init.t4.rc, files kept in /t4/wifi):
```
mount none /t4/wifi/wpa_supplicant /system/bin/wpa_supplicant bind
# optional: mount none /t4/wifi/wpa_cli /system/bin/wpa_cli bind
# optional: mount none /t4/wifi/wpa_supplicant.conf /system/etc/wifi/wpa_supplicant.conf bind
```
(chmod 0755 root:root on the binaries; `chmod 0755 /t4/wifi`.) If SELinux is enforcing, also
`chcon u:object_r:wpa_exec:s0` the binary (file_contexts: /system/bin/wpa_supplicant = wpa_exec).

init.rc fragment (variant A = what AOSP KK devices do; already in `../android/init.t4-wifi.rc`):
```
on post-fs-data
    mkdir /data/misc/wifi 0770 wifi wifi
    mkdir /data/misc/wifi/sockets 0770 wifi wifi
    mkdir /data/misc/dhcp 0770 dhcp dhcp
    chown dhcp dhcp /data/misc/dhcp

on boot
    setprop wifi.interface wlan0
    setprop wifi.supplicant_scan_interval 15

service wpa_supplicant /system/bin/wpa_supplicant -iwlan0 -Dnl80211 -c/data/misc/wifi/wpa_supplicant.conf -O/data/misc/wifi/sockets -e/data/misc/wifi/entropy.bin -g@android:wpa_wlan0
    class main
    socket wpa_wlan0 dgram 660 wifi wifi
    disabled
    oneshot

service dhcpcd_wlan0 /system/bin/dhcpcd -ABKL
    class main
    disabled
    oneshot

service iprenew_wlan0 /system/bin/dhcpcd -n
    class main
    disabled
    oneshot
```
- No `user`/`group` lines (as on AOSP KK Nexus devices): it starts as root and `os_program_init()` drops to
  uid/gid wifi(1010) + groups inet,wifi,keystore keeping CAP_NET_ADMIN|CAP_NET_RAW.
- `-g@android:wpa_wlan0` = global ctrl iface on the init socket /dev/socket/wpa_wlan0; it accepts the KK framework's
  `IFNAME=wlan0 <cmd>` commands and sends events as `IFNAME=wlan0 <N>CTRL-EVENT-...`.
  `-O/data/misc/wifi/sockets` puts the per-interface socket at /data/misc/wifi/sockets/wlan0 (for wpa_cli) so it
  does not fight over the init socket.
- Service names must be exactly `wpa_supplicant`, `dhcpcd_wlan0`, `iprenew_wlan0`; prop `wifi.interface=wlan0`
  (the HAL reads it before `ctl.start wpa_supplicant`, then waits for `init.svc.wpa_supplicant=running`).
- init ignores a second definition of an existing service name: if any loaded .rc already defines
  `wpa_supplicant` (e.g. an old `-Dwext -ieth0` one from the ICS-ported init.rc in `kk/root/init.rc`), delete it.

**Socket-path rule (important):** the KK HAL connects to `/data/system/wpa_supplicant/wlan0` if the directory
`/data/system/wpa_supplicant` exists, otherwise to `@android:wpa_wlan0`. For variant A make sure it does not exist
(`rm -rf /data/system/wpa_supplicant` as root once, e.g. in t4-wifi-load.sh; ICS-era setups and the old wrapper used it).
Variant B (if that directory must stay): replace the `-g@android:wpa_wlan0` argument with
`-g/data/system/wpa_supplicant/wlan0 -G1010`, drop the `socket` line, and add
`mkdir /data/system/wpa_supplicant 0770 wifi wifi` in post-fs-data. Same binary, no rebuild.

`/data/misc/wifi/wpa_supplicant.conf` (owner system:wifi, mode 0660; the HAL rewrites `ctrl_interface=` to the
wifi.interface name if it is not a DIR=/absolute form, which is fine because `-O` overrides it):
```
ctrl_interface=wlan0
update_config=1
device_name=iPhone4
manufacturer=Apple
model_name=iPhone4
device_type=10-0050F204-5
config_methods=physical_display virtual_push_button
p2p_disabled=1
```
(`p2p_disabled` is silently ignored by this non-P2P build because of WPA_IGNORE_CONFIG_ERRORS; same text as
`../android/wpa_supplicant.conf`.) The entropy file is created by the HAL.

Debug: `logcat -s wpa_supplicant WifiStateMachine WifiMonitor WifiHW`; manual test as root:
`wpa_cli -p /data/misc/wifi/sockets -i wlan0 scan` / `scan_results` (or run the binary by hand with `-dd`).

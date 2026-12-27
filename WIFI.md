# Wi-Fi guide

Wi-Fi is set up by the normal install, so there is nothing extra to download or compile:
`./install.sh flash-image` copies the Wi-Fi chip's firmware (BCM4329) from your phone's own iOS and gives
it your phone's MAC address. Android then loads the driver by itself at every boot.

## Connecting (on the phone)

1. Boot Android and wait about **30 seconds** after the lock screen appears (the driver starts in the
   background).
2. **Settings > Wi-Fi**, switch it **On**.
3. Tap your network, type the password, tap **Connect**.

Works with open, WPA and WPA2 (personal) networks on 2.4 GHz. The iPhone 4 has **no 5 GHz** Wi-Fi: if your
router only shows a 5 GHz network, turn on its 2.4 GHz band.

Android remembers the network; next time it connects by itself.

## If it does not work: let the script check it

Leave Android running, plug the USB cable into the PC, then in this folder:

```
./install.sh wifi
```

It connects to the phone over the cable (asks for your PC password once) and checks, in order:

| Line | If it says MISSING / NO |
|---|---|
| firmware | The firmware was not copied. Back to iOS (Power + Home), then run `./install.sh flash-image` again. |
| MAC address | Same: run `./install.sh flash-image` again. |
| wlan0 (Wi-Fi card) | The driver could not start the chip. Run `./install.sh wifi restart`; if that does not help, **reboot Android** (Power + Home, then boot again from the app). The chip only fully resets on a reboot. |
| connected: no | Normal until you pick a network in Settings > Wi-Fi. If you did and it keeps failing: check the password, and that the network is 2.4 GHz WPA/WPA2. |
| internet: NO | The phone is on your Wi-Fi but gets no internet: check the router; try another network (e.g. a phone hotspot). |

Other commands:

```
./install.sh wifi restart    # Wi-Fi off and on again (same as the switch in Settings)
./install.sh wifi log        # saves all Wi-Fi logs to work/wifi-logs-<time>/ (MAC addresses blanked)
./install.sh adb             # just connect adb over the cable (for your own commands)
```

When asking for help, attach the folder that `./install.sh wifi log` made.

## Known limits

- The firmware is Apple's own file from your iOS 6.1.3. The tested version is **4.221.90.5**; the installer
  warns if your phone has a different one (Wi-Fi may then not work, everything else will).
- If you installed with `REAL_MAC=0`, every phone uses the same placeholder MAC `02:1a:11:00:00:01`. That is
  fine unless two such phones are on the same network.
- Every few boots the chip may not start (`wlan0` missing): the loader already retries a few driver
  variants by itself; if all fail, reboot Android.
- Android 4.4 and 5.1 use the same driver and `wpa_supplicant`. 5.1 also needs `libt4wpa.so`, see
  [docs/ANDROID51.md](docs/ANDROID51.md).
- Slow scans and lost connections had one cause, fixed 2026-12-23: the chip's firmware leaves two fields of its events
  uninitialised and the driver threw those events away (5 of 5 reconnects in 3-4 s since).
- Developers: driver details are in `wifi/README.md` and `wifi/DEBUG-UPLOAD.md`.

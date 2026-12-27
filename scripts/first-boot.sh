#!/usr/bin/env bash
# first-boot.sh (./install.sh first-boot) -- prints what to do on the phone. Touches nothing.
cat <<'EOF'

== Booting Android (no computer needed; you can unplug the USB cable)

  1. On the iPhone (in iOS), open the app "Android" (Ip4Boot) on the home screen.
  2. Tap "Boot Android", then "Boot" in the dialog. iOS closes.
  3. The screen goes DARK. Leave it: after about 2 minutes it wakes up by itself
     (pressing Home once, 3-5 seconds after it went dark, wakes it sooner).
  4. The FIRST boot takes 3-5 minutes more (Android prepares its apps). Later boots: ~2 minutes.
     Android 4.4: the boot animation plays until the lock screen appears.
     Android 5.1: the screen stays dark (first boot: up to 10 minutes, on USB power), and shortly after the
     interface appears it restarts once to set the screen size.
  5. Unlock, go through the setup screens, then Settings > Wi-Fi to connect.

  Buttons:  Home = Home   |   Power = screen off/on, hold = power menu
            Volume = volume   |   Ring/silent switch = Back (flip it either way)

  Back to iOS: hold Power + Home ~10 s until the Apple logo appears (iOS starts; Android's
  apps and data stay on the phone for next time). The same gets you out of a frozen screen.

  More: TROUBLESHOOTING.md (adb over USB, logs, turning off the 1 GHz overclock, ...)
EOF

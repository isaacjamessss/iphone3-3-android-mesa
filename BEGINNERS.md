# Beginner's guide (no experience needed)

This walks you through the whole install, from a plain iPhone 4 to Android running on it. You do **not**
compile anything and you do **not** download anything by hand: the scripts fetch every missing piece
(Google's Android image, Apple's bootloader files, ringtones) and everything else is already prebuilt in
this repository.

> **Work in progress — read this first.**
> - The Android UI **is drawn by the GPU** (open-source driver), but it is still **slow and choppy**:
>   expect lag when scrolling, opening apps and pulling down the status bar.
> - **Games are work in progress and mostly don't start yet** (black screen, or they close right away).
>   Treat this as a tech demo, not a daily phone.
> - The CPU runs **overclocked to 1 GHz** (stock is 800 MHz; 1 GHz is the iPad 1's clock, at stock
>   voltage). It has been stable on the test phone. If yours crashes or gets hot, switch it off (see
>   "Turning off the overclock" below).
> - The newest GPU speed-up build in this repo **has not been run on the phone yet**: if the screen shows
>   glitches, see TROUBLESHOOTING.md ("Mesa CPU-saving caches").
> - No calls, SMS, mobile data, camera, Bluetooth or microphone.
> - iOS stays installed and the phone always powers on into iOS. Android is something you start from iOS.

## 0. What you need

| | |
|---|---|
| Phone | **iPhone 4 CDMA** (Verizon/Sprint, model **A1349** on the back). The GSM iPhone 4 (A1332) will NOT work. |
| iOS | **6.1.3, jailbroken** (p0sixspwn). If you are on another version, look up "Legacy iOS Kit" to restore/downgrade to 6.1.3 first. |
| PC | Any **Linux** PC (Ubuntu, Mint, Debian, Fedora, Arch...) with ~6 GB free and internet. A live USB works too. |
| Cable | A working 30-pin USB cable. |
| Time | ~30–45 minutes, mostly waiting. |

Make a backup of the phone in iTunes/Finder first, just in case.

## 1. Prepare the phone (in iOS)

1. Open **Cydia**. Search for and install:
   - **OpenSSH**
   - **Link Identity Editor** (this is `ldid`)
2. (Recommended) Change the root password. Cydia's default is `alpine`. The installer asks for it a few
   times; if you never changed it, type `alpine`.
3. Settings > General > Usage: you need about **4 GB free** (only the first time).
4. Settings > General > Auto-Lock > **Never** while installing (so the phone does not lock mid-step).

## 2. Prepare the PC

Open a terminal and run:

```
git clone https://github.com/isaacjamessss/iphone3-3-android-mesa.git
cd iphone3-3-android-mesa
./install.sh setup-pc
```

`setup-pc` installs every program the installer needs, using your distribution's package manager (it asks
for your PC password). (No `git`? Install it first: `sudo apt install git` / `sudo pacman -S git` /
`sudo dnf install git`.)

Then plug the iPhone in, unlock it, tap **Trust** if it asks, and run:

```
./install.sh check
```

Everything should say `ok`. If something says `MISSING` or `WARNING`, it tells you what to do.

## 3. Install (one command)

```
./install.sh all
```

This runs every step in order and pauses between them. What you will be asked:

| Prompt | What to do |
|---|---|
| `root@127.0.0.1's password:` | Type the iPhone's root password (`alpine` if you never changed it). Nothing shows while you type; that's normal. |
| `[type yes]` | Read the question, then type `yes` and press Enter. Anything else cancels safely. |
| **DFU mode** (partition step, first time only) | Hold **Power + Home** for 10 s, let go of **Power** but keep holding **Home** for another 10 s. The screen stays **completely black** — that is correct. If you see an Apple logo or a cable/iTunes picture, try again. |
| "phone restarted" | Wait for iOS, unlock, then press Enter. |

If a step fails, it says why. Fix that, then run just that step again (for example
`./install.sh flash-image`) and continue with the next ones by hand:

```
./install.sh check
./install.sh partitions
./install.sh image
./install.sh flash-image
./install.sh boot-files
./install.sh first-boot
```

## 4. Boot Android

1. On the iPhone, open the app **Android** (Ip4Boot) > **Boot Android** > **Boot**.
2. The screen goes **dark for about 2 minutes**. That's normal. Don't touch it (pressing Home once,
   3–5 seconds after it goes dark, wakes it sooner).
3. The **first** boot takes another 3–5 minutes. There is no boot animation.
4. Unlock, finish setup, then Settings > Wi-Fi.

**Buttons:** Home = Home · Power = screen off/on (hold = power menu) · Volume = volume ·
**Ring/silent switch = Back**.

**Headphones:** Android does not notice when you plug them in. Open the **Audio Output** app and tap
**Headphones** (or **Speaker** to switch back).

**Wi-Fi:** Settings > Wi-Fi > tap your network > password. If it doesn't show up, see [WIFI.md](WIFI.md)
(`./install.sh wifi` checks everything for you).

**Back to iOS:** hold **Power + Home** ~10 s until the Apple logo. Your Android apps and files stay on the
phone for next time. This also gets you out of anything frozen.

## Turning off the overclock

If Android crashes, freezes under load or the phone gets hot, go back to the stock 800 MHz.
With Android running and adb connected (see [TROUBLESHOOTING.md](TROUBLESHOOTING.md#getting-a-shell--adb)):

```
adb shell rm /t4/oc-1000      # stock 800 MHz from the next boot
adb shell touch /t4/oc-1000   # 1 GHz again
```

## Something went wrong?

See [TROUBLESHOOTING.md](TROUBLESHOOTING.md). Power + Home always gets you back to iOS, and nothing in this
install replaces or changes iOS's own boot.

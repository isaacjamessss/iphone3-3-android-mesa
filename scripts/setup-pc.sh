#!/usr/bin/env bash
# setup-pc.sh (./install.sh setup-pc) -- install every PC package the installer needs, with your
# distribution's package manager. Asks before it installs anything. Supports Debian/Ubuntu/Mint/Pop!_OS,
# Arch/Manjaro/EndeavourOS/CachyOS and Fedora. On anything else it prints what to install.
set -euo pipefail
. "$(dirname "$0")/lib.sh"

DEB="python3 python3-cryptography curl unzip fakeroot e2fsprogs cpio gzip patch clang llvm openssh-client
     libimobiledevice-utils libusbmuxd-tools usbmuxd git adb picocom"
ARCH="python python-cryptography curl unzip fakeroot e2fsprogs cpio gzip patch clang llvm openssh
      libimobiledevice libusbmuxd usbmuxd git android-tools picocom"
FED="python3 python3-cryptography curl unzip fakeroot e2fsprogs cpio gzip patch clang llvm openssh-clients
     libimobiledevice-utils libusbmuxd-utils usbmuxd git android-tools picocom"

if command -v apt-get >/dev/null; then pm="apt-get install -y"; pkgs=$DEB; pre="apt-get update"
elif command -v pacman >/dev/null; then pm="pacman -S --needed --noconfirm"; pkgs=$ARCH; pre=""
elif command -v dnf >/dev/null; then pm="dnf install -y"; pkgs=$FED; pre=""
else
    say "Unknown Linux distribution"
    info "Install these with your package manager (Debian names), then run ./install.sh check:"
    info "$(echo $DEB)"
    exit 1
fi

say "Installing the PC packages"
info "Command: sudo $pm $(echo $pkgs)"
ask "Install them now? (asks for your PC password)" || die "nothing installed"
[ -n "$pre" ] && sudo $pre
# shellcheck disable=SC2086
sudo $pm $pkgs

# usbmuxd is what lets the PC talk to an iPhone over USB; make sure it can start.
if command -v systemctl >/dev/null; then
    sudo systemctl enable --now usbmuxd 2>/dev/null || true   # on most distros it starts on plug-in anyway
fi

say "Done. Next: ./install.sh check"

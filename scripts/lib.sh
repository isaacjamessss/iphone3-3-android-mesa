# lib.sh -- shared helpers for install.sh and scripts/*.sh (sourced, not run).
# shellcheck shell=bash

REPO=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
WORK=${WORK:-$REPO/work}              # everything downloaded or built goes here (git-ignored)
SSH_PORT=${SSH_PORT:-2223}            # local port iproxy forwards to the phone's ssh (port 22)
mkdir -p "$WORK"

# The only phone this was built and tested on.
WANT_PRODUCT=iPhone3,3                # iPhone 4 CDMA (n92ap)
WANT_IOS=6.1.3

# Google's Android 4.4.2 SDK system image (armeabi-v7a, revision 5) -- the KitKat this port runs.
SDK_URL=https://dl.google.com/android/repository/sys-img/android/armeabi-v7a-19_r05.zip
SDK_SHA256=ca7440cade53d829a8cace857cfad9afaa174c286d1b7a5d139e73cfcfde45d7
# Google's Android 5.1.1 SDK system image (armeabi-v7a, revision 2) -- the Lollipop this port runs.
SDK51_URL=https://dl.google.com/android/repository/sys-img/android/armeabi-v7a-22_r02.zip
SDK51_SHA256=5d8fd19b18ae70859b9c826b7c642ffe4f728ce253e5f91c883bdb912f3582d4
# Optional, KitKat only: Android's ringtones / notification / alarm / UI sounds (KitKat's SDK image has none):
# AOSP frameworks/base/data/sounds at android-4.0.4_r2.1 (Apache-2.0), files listed in image/sounds-list.txt.
SOUNDS_URL=https://android.googlesource.com/platform/frameworks/base/+archive/refs/tags/android-4.0.4_r2.1/data/sounds.tar.gz

# LwVM partition the whole Android lives on (iOS calls it disk0s1s5, name "Linux").
LINUX_PART=/dev/rdisk0s1s5
LINUX_SYS_PART=/dev/rdisk0s1s4        # "LinuxSystem": created by the partition step, unused by this build

# which Android $WORK/stage holds: its OS file (kk44gpu = 4.4.2, lp51 = 5.1.1)
staged_os() { cat "$WORK/stage/OS" 2>/dev/null || true; }
os_name() { case "$1" in kk44gpu) echo "Android 4.4.2" ;; lp51) echo "Android 5.1.1" ;; *) echo "unknown Android ($1)" ;; esac; }

say()  { printf '\n\033[1m== %s\033[0m\n' "$*"; }
info() { printf '   %s\n' "$*"; }
warn() { printf '\n\033[33mWARNING: %s\033[0m\n' "$*" >&2; }
die()  { printf '\n\033[31mERROR: %s\033[0m\n' "$*" >&2; exit 1; }

# ask "question" -> returns 0 only if the user types yes (ASSUME_YES=1 skips the question)
ask() {
    [ "${ASSUME_YES:-0}" = 1 ] && return 0
    local a
    read -r -p "$1 [type yes] " a
    [ "$a" = yes ]
}

need() {  # need CMD "package hint"
    command -v "$1" >/dev/null 2>&1 || die "'$1' is missing. Install: $2"
}

# --- the phone in iOS, over USB --------------------------------------------------------------
# One ssh connection per step (ControlMaster): you type the iOS root password once.
CTL=$WORK/.ssh-ctl-$$
iosh() {
    ssh -p "$SSH_PORT" -o ControlMaster=auto -o ControlPath="$CTL" -o ControlPersist=600 \
        -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null -o LogLevel=ERROR \
        -o HostKeyAlgorithms=+ssh-rsa -o PubkeyAcceptedAlgorithms=+ssh-rsa root@127.0.0.1 "$@"
}
ios_close() { ssh -o ControlPath="$CTL" -O exit root@127.0.0.1 >/dev/null 2>&1 || true; }
trap ios_close EXIT

# ios_up: refuse anything but a jailbroken iPhone3,3 on iOS 6.1.3 with OpenSSH, then open ssh.
ios_up() {
    need ideviceinfo "libimobiledevice (Debian/Ubuntu: libimobiledevice-utils, Arch: libimobiledevice)"
    need iproxy "libusbmuxd-tools (Arch: libusbmuxd)"
    local p v
    p=$(ideviceinfo -k ProductType 2>/dev/null || true)
    [ -n "$p" ] || die "no iPhone found on USB in iOS. Plug it in, unlock it, tap 'Trust' if asked."
    [ "$p" = "$WANT_PRODUCT" ] || die "this is a $p. Only the iPhone 4 CDMA ($WANT_PRODUCT) is supported."
    v=$(ideviceinfo -k ProductVersion 2>/dev/null || true)
    [ "$v" = "$WANT_IOS" ] || die "iOS $v found; iOS $WANT_IOS (jailbroken) is required."
    pgrep -f "iproxy $SSH_PORT" >/dev/null 2>&1 || pgrep -f "iproxy.*$SSH_PORT" >/dev/null 2>&1 ||
        { iproxy "$SSH_PORT" 22 >/dev/null 2>&1 & sleep 1; }
    if [ -z "${IOS_SSH_ANNOUNCED:-}" ]; then
        info "Connecting to the iPhone over USB (ssh root@iPhone)."
        info "Type the iOS root password when asked (Cydia's default is 'alpine' -- change it with passwd)."
        IOS_SSH_ANNOUNCED=1
    fi
    iosh true || die "ssh to the phone failed. Is OpenSSH installed from Cydia? Is the password right?"
}

# put LOCAL REMOTE: copy a file to the phone, check it arrived intact, then move it in place.
put() {
    iosh "cat > '$2.new'" < "$1"
    [ "$(iosh "cat '$2.new'" | md5sum | cut -d' ' -f1)" = "$(md5sum < "$1" | cut -d' ' -f1)" ] ||
        die "$2: copy to the phone was corrupted (USB cable?). Nothing was replaced; run the step again."
    iosh "mv '$2.new' '$2'"
}

# put_tool LOCAL NAME: an iOS helper binary -> /var/root/mt/NAME, signed on the phone with ldid.
put_tool() {
    iosh 'mkdir -p /var/root/mt'
    put "$1" "/var/root/mt/$2"
    iosh "cd /var/root/mt && ldid -S '$2' && chmod 755 '$2'"
}

ios_tools() {
    iosh 'which ldid >/dev/null 2>&1' || die "ldid is missing on the phone: install 'Link Identity Editor' (ldid) from Cydia."
    for t in t4-sparseput devsize; do put_tool "$REPO/ios/tools/$t" "$t"; done
}

# fakeroot with one saved state for the whole build: file owners (root, Android's system user...)
# survive between the 'image' and 'flash-image' steps without ever needing sudo.
FR_STATE=$WORK/fakeroot.state
fr() {
    need fakeroot "fakeroot"
    if [ -f "$FR_STATE" ]; then fakeroot -i "$FR_STATE" -s "$FR_STATE" -- "$@"
    else fakeroot -s "$FR_STATE" -- "$@"; fi
}

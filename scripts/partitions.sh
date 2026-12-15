#!/usr/bin/env bash
# partitions.sh -- make sure the phone has the LwVM partitions "LinuxSystem" (disk0s1s4) and
# "Linux" (disk0s1s5) next to iOS. This build keeps ALL of Android (system, apps, your data) on
# "Linux"; "LinuxSystem" is left unused.
#
# The partitions are exactly the ones the earlier project github.com/isaacjamessss/iphone-4-android
# (nand-build/) creates, and its installer is what makes them: iOS shrinks its own Data partition
# (nothing is deleted), and a small Linux kernel booted over USB writes the new partition table.
# If your phone already ran that project's NAND install, it already has them: this step only checks.
set -euo pipefail
. "$(dirname "$0")/lib.sh"

ios_up
if iosh "ls $LINUX_PART" >/dev/null 2>&1; then
    iosh 'mkdir -p /var/root/mt'; put_tool "$REPO/ios/tools/devsize" devsize
    sz=$(iosh "/var/root/mt/devsize $LINUX_PART" | tr -d '\r')
    say "The phone is already partitioned: Linux = $((sz / 1024 / 1024)) MiB ($LINUX_PART)."
    [ "$sz" -ge $((2 * 1024 * 1024 * 1024)) ] ||
        warn "the Linux partition is smaller than 2 GiB: Android fits, but leaves little room for apps."
    info "Next: ./install.sh image   (then ./install.sh flash-image)"
    exit 0
fi

U=$(iosh "df -k /private/var | tail -1" | awk '{print int($3/1024), int($4/1024)}')
say "This phone has no Linux partition yet."
cat <<EOF
   iOS Data: ${U% *} MB used, ${U#* } MB free.
   The partition step shrinks iOS's Data partition to (used + 1 GiB) and turns the freed space into
   LinuxSystem (512 MiB) + Linux (the rest). Android needs at least ~2 GiB of Linux, so free up at
   least ~3.5 GB in iOS first (delete apps/media) if you have less.

   How it works (from github.com/isaacjamessss/iphone-4-android, nand-build/install-nand.sh):
     1. 'ios-prep' (phone in iOS): backs up the partition table to the PC, iOS shrinks Data live.
     2. 'lwvm' (phone in DFU mode): boots a small Linux over USB that writes the new partition table
        (dry run first). Needs sudo (USB access) and adb on this PC.
   Make an iTunes/Finder backup of the phone first. iOS keeps working afterwards.

   This script can fetch that project (into $WORK/iphone-4-android) and run those two stages for you.
   Do NOT run its 'fill' or 'boot' stages: those install the older Android 4.0 build.
EOF
P=$WORK/iphone-4-android
if [ -f "$P/nand-build/install/lwvm-plan.bin" ]; then
    info "ios-prep was already done on this PC ($P/nand-build/install/lwvm-plan.bin): going on to 'lwvm'."
else
    ask "Fetch github.com/isaacjamessss/iphone-4-android and run 'ios-prep' now?" || { echo "Stopped (nothing written)."; exit 1; }
    need git "git"
    if [ ! -d "$P/nand-build" ]; then
        say "Downloading the partitioning tools (git clone, ~450 MB: it is the whole older project)"
        git clone --depth 1 https://github.com/isaacjamessss/iphone-4-android.git "$P"
    fi
    ios_close
    (cd "$P/nand-build" && SSH_PORT=$SSH_PORT ./install-nand.sh ios-prep)
fi

say "Now put the phone in DFU mode"
cat <<'EOF'
   Keep it on USB. Hold Power + Home for 10 s, release Power but keep holding Home for another
   10 s. The screen stays BLACK (Apple logo or "connect to iTunes" picture = start over).
EOF
ask "Is the phone in DFU mode (black screen)?" || { echo "Run './install.sh partitions' again when ready (ios-prep is done)."; exit 1; }
(cd "$P/nand-build" && ./install-nand.sh lwvm)

say "Partitions written. The phone reboots into iOS (the first boot is slower)."
info "When iOS is up again: ./install.sh image   (if not done yet), then ./install.sh flash-image"

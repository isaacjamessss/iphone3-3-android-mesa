#!/usr/bin/env bash
# all.sh [5.1] (./install.sh all | all51) -- run every install step in order, stopping between steps so you can
# read what happened. Safe to run again after a failure: finished steps are quick to redo, and every
# step that writes to the phone still asks first.
set -euo pipefail
. "$(dirname "$0")/lib.sh"
S=$REPO/scripts
V=${1:-4.4}; IMG=image; [ "$V" != 5.1 ] || IMG=image51

pause() {  # pause "what to do before the next step"
    [ "${ASSUME_YES:-0}" = 1 ] && return 0
    printf '\n\033[1m-> %s\033[0m\n' "$1"
    read -r -p "   Press Enter to continue (Ctrl+C stops; you can resume with the single step later) " _
}

step() {  # step NAME SCRIPT [ARGUMENT]
    say "STEP $1"
    if ! bash "$S/$2" ${3:+"$3"}; then
        echo
        echo "Step '$1' stopped. Fix what it says above, then run:  ./install.sh $1"
        echo "and afterwards continue with the remaining steps one by one (see README.md)."
        exit 1
    fi
}

pause "Plug the iPhone in with USB, unlock it, and leave it on the iOS home screen."
step check       check.sh
step partitions  partitions.sh
pause "If the phone restarted, wait until iOS is back on the home screen and unlock it."
step "$IMG"      build-image.sh "$V"
step flash-image flash-image.sh
step boot-files  boot-files.sh
bash "$S/first-boot.sh"

# tapl.sh: real cold launch of Settings by tapping its icon in the app drawer; prints ActivityManager's "Displayed" time
B=/t4ram/busybox
for r in 1 2 3; do
  am force-stop com.android.settings; input keyevent 3; sleep 2
  /t4ram/tdrag 320 905 320 905 30; sleep 3
  logcat -c; /t4ram/tdrag 86 456 86 456 30; sleep 5
  logcat -d -s ActivityManager | $B grep -o "Displayed com.android.settings[^ ]* [^ ]*"
done
input keyevent 3

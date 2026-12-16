#!/t4ram/busybox sh
# t4-settings (2026-12-15): once, after the first full boot. Touch, lock-screen and dial-pad sounds off: every UI
# sound opened the audio stream for ~5 s (with the old PIO driver that was ~12.7k timer interrupts a second).
# Animations 0.5x: fewer frames to draw on this single core. Change them back in Settings any time; delete
# /data/local/.t4-settings to apply the defaults again on the next boot.
F=/data/local/.t4-settings
[ -e $F ] && exit 0
S=/system/bin/settings
$S put system sound_effects_enabled 0
$S put system lockscreen_sounds_enabled 0
$S put system dtmf_tone 0
$S put system haptic_feedback_enabled 0
$S put global window_animation_scale 0.5
$S put global transition_animation_scale 0.5
$S put global animator_duration_scale 0.5
/t4ram/busybox touch $F

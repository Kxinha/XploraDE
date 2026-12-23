# 5.7 Settings > Mouse & touchpad writes xde.conf, the compositor reloads it; KDE values are the fallback.
source /proj/tests/lib.sh
C=$XDG_CONFIG_HOME/xplora-de/xde.conf
printf '[Libinput][Defaults][Pointer]\nPointerAcceleration=0.300\nPointerAccelerationProfile=1\n' > $XDG_CONFIG_HOME/kcminputrc
xde_start
for i in $(seq 50); do dump | grep -q "^layer.xde-bar" && break; sleep 0.1; done
check "KDE flat profile and speed 0.30 picked up" "dump | grep -q $'^mouse\t0.30\tflat'"
/proj/build/xde-settings mouse >/tmp/set.log 2>&1 &
check "Settings opens on the Mouse page" "wait_win Settings"
sleep 0.6
grim $OUT/t57-mouse.png
press 1011
check "speed + goes from KDE 30 to 40" "grep -q '^mouse_speed = 40' $C"
check "compositor reloaded speed 0.40" "dump | grep -q $'^mouse\t0.40'"
press 1021
check "Adaptive pill writes mouse_accel" "grep -q '^mouse_accel = adaptive' $C"
press 1031
check "scroll speed + writes 125" "grep -q '^scroll_speed = 125' $C"
check "compositor scroll factor 1.25" "dump | grep -q $'^mouse\t0.40\tadaptive\t0\t0\t1.25'"
press 1040
check "natural scrolling toggle" "grep -q '^mouse_natural = 1' $C"
press 1001
check "Right handed pill: left handed mode" "grep -q '^mouse_left_handed = 1' $C"
check "compositor has natural + left handed" "dump | grep -q $'^mouse\t0.40\tadaptive\t1\t1'"
summary

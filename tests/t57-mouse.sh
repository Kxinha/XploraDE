# 5.7 Settings > Mouse & touchpad writes xde.conf, the compositor reloads it; KDE values are the fallback.
source /proj/tests/lib.sh
C=$XDG_CONFIG_HOME/xplora-de/xde.conf
printf '[Libinput][Defaults][Pointer]\nPointerAcceleration=0.300\nPointerAccelerationProfile=1\n' > $XDG_CONFIG_HOME/kcminputrc
xde_start
for i in $(seq 50); do dump | grep -q "^layer.xde-bar" && break; sleep 0.1; done
check "KDE flat profile and speed 0.30 picked up" "dump | grep -q $'^mouse\t0.30\tflat'"
f(){ IFS=$'\t' read _ _ X Y W H _ <<<"$(win Settings)"; }
click(){ ctl cursor $1 $2; ctl press 0; ctl release 0; sleep 0.5; }
at(){ click $((X + $1)) $((Y + 32 + $2)); }
/proj/build/xde-settings mouse >/tmp/set.log 2>&1 &
check "Settings opens on the Mouse page" "wait_win Settings"
sleep 0.6; f; CW=$(( W - 340 < 980 ? W - 340 : 980 )); X0=300
grim $OUT/t57-mouse.png
at $((X0 + CW - 40)) $((108 + 64 + 32))
check "speed + goes from KDE 30 to 40" "grep -q '^mouse_speed = 40' $C"
check "compositor reloaded speed 0.40" "dump | grep -q $'^mouse\t0.40'"
at $((X0 + CW - 60)) $((108 + 128 + 32))
check "Adaptive pill writes mouse_accel" "grep -q '^mouse_accel = adaptive' $C"
at $((X0 + CW - 40)) $((108 + 192 + 32))
check "scroll speed + writes 125" "grep -q '^scroll_speed = 125' $C"
check "compositor scroll factor 1.25" "dump | grep -q $'^mouse\t0.40\tadaptive\t0\t0\t1.25'"
at $((X0 + CW - 40)) $((108 + 256 + 32))
check "natural scrolling toggle" "grep -q '^mouse_natural = 1' $C"
at $((X0 + CW - 50)) $((108 + 32))
check "Right handed pill: left handed mode" "grep -q '^mouse_left_handed = 1' $C"
check "compositor has natural + left handed" "dump | grep -q $'^mouse\t0.40\tadaptive\t1\t1'"
summary

# 2.4 multi monitor + hotplug: 2 headless outputs, one taskbar each, windows evacuated on unplug.
source /proj/tests/lib.sh
export XDE_HEADLESS_OUTPUTS=2
xde_start
bars(){ dump | awk -F'\t' '$1=="layer"&&$2=="xde-bar"&&$8==1' | wc -l; }
for i in $(seq 50); do [ "$(bars)" = 2 ] && break; sleep 0.1; done
dump | grep -E "^(output|usable|layer)"
check "2 outputs side by side" "dump | grep -q $'^output\tHEADLESS-1\t0\t0\t1280\t720' && dump | grep -q $'^output\tHEADLESS-2\t1280\t0\t1280\t720'"
check "one taskbar per monitor" "[ $(bars) = 2 ] && dump | grep -q $'^layer\txde-bar\t2\t1280\t672\t1280\t48'"
check "both usable areas exclude their bar" "[ \$(dump | grep -c $'^usable\t.*\t1280\t672$') = 2 ]"
f(){ IFS=$'\t' read _ _ X Y W H _ _ MAX _ <<<"$(win $1)"; }
ctl cursor 400 300; foot -T A -w 500x300 sleep 60 & wait_win A
ctl cursor 1680 300; foot -T B -w 400x250 sleep 60 & wait_win B
f A; check "A opens on monitor 1 ($X)" "[ $X -lt 1280 ]"
f B; check "B opens on the main monitor even with the mouse on the other ($X)" "[ $X -lt 1280 ]"
carry B 1880 300
f B; check "B dragged to monitor 2 ($X)" "[ $X -ge 1280 ]"
BP=$(pgrep -x xde-bar)
check "one bar process for both monitors" "[ $(pgrep -cx xde-bar) = 1 ]"
# maximize B on monitor 2
click(){ ctl cursor $1 $2; ctl press 0; ctl release 0; }
f B; click $((X+W-46-23)) $((Y+16)); sleep 0.4; f B
check "maximize on monitor 2 fills it ($X,$Y ${W}x$H)" "[ $MAX = 1 ] && [ $X = 1280 ] && [ $W = 1280 ] && [ $H = $((720-48-32)) ]"
# Start menu from the second taskbar opens on that monitor
click $((1280+576+20)) 696  # Start tile: (1280-(3*40+2*4))/2; sleep 0.5
IFS=$'\t' read _ _ _ MX MY MW MH _ <<<"$(dump | grep $'^layer\txde-start')"
check "Start on bar 2 opens the menu on monitor 2 ($MX)" "[ -n \"$MX\" ] && [ $MX -ge 1280 ]"
grim -o HEADLESS-1 $OUT/t24-mon1.png; grim -o HEADLESS-2 $OUT/t24-mon2.png
wtype -k Escape; sleep 0.3
# unplug monitor 2
ctl output del HEADLESS-2; sleep 0.6
dump | grep -E "^(output|usable|layer|win)"
check "monitor 2 gone, its bar closed" "! dump | grep -q HEADLESS-2 && [ $(bars) = 1 ]"
check "bar process survived the unplug" "kill -0 $BP"
f B; check "maximized B moved to monitor 1 ($X,$Y ${W}x$H)" "[ $X = 0 ] && [ $W = 1280 ] && [ $H = $((720-48-32)) ]"
f A; check "A untouched ($X)" "[ $X -lt 1280 ]"
grim $OUT/t24-unplugged.png
# plug a bigger one
ctl output add 1920x1080; sleep 0.8
dump | grep -E "^(output|usable|layer)"
check "new 1920x1080 monitor at the right" "dump | grep -q $'^output\tHEADLESS-3\t1280\t0\t1920\t1080'"
check "new taskbar on it, full width" "[ $(bars) = 2 ] && dump | grep -q $'^layer\txde-bar\t2\t1280\t1032\t1920\t48'"
check "its usable area" "dump | grep -q $'^usable\tHEADLESS-3\t1280\t0\t1920\t1032'"
grim -o HEADLESS-3 $OUT/t24-plugged.png
# unplug the first monitor while a window sits there
ctl output del HEADLESS-1; sleep 0.6
dump | grep -E "^(output|win)"
f A; check "A still on screen on the remaining monitor ($X)" "[ $X -ge 0 ] && dump | grep -q $'^output\tHEADLESS-3\t0\t0'"
check "bar alive, xde alive" "kill -0 $BP && kill -0 $XDE_PID"
grim $OUT/t24-only3.png
T0=$(awk '{print $14+$15}' /proc/$BP/stat); sleep 3; T1=$(awk '{print $14+$15}' /proc/$BP/stat)
check "bar idle 0 ticks after hotplug" "[ $T0 = $T1 ]"
summary

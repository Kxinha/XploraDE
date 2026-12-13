# 5.3 Settings: Taskbar page (edge, alignment, screens, menu style), main display button, refresh stepper.
source /proj/tests/lib.sh
export XDE_HEADLESS_OUTPUTS=2
eval $(dbus-daemon --session --fork --print-address=1 | sed 's/^/export DBUS_SESSION_BUS_ADDRESS=/')
B=$XDG_CONFIG_HOME/xplora-de/bar.conf; C=$XDG_CONFIG_HOME/xplora-de/xde.conf
rm -f $B $C
xde_start
for i in $(seq 50); do [ "$(dump | grep -c '^layer.xde-bar')" -ge 2 ] && break; sleep 0.1; done
f(){ IFS=$'\t' read _ _ X Y W H _ <<<"$(win Settings)"; }
click(){ ctl cursor $1 $2; ctl press 0; ctl release 0; sleep 0.4; }
at(){ click $((X + $1)) $((Y + 32 + $2)); }
ctl cursor 400 300
/proj/build/xde-settings taskbar >/tmp/set.log 2>&1 &
check "Settings opens on the Taskbar page" "wait_win Settings"
sleep 0.6; f; CW=$(( W - 340 < 980 ? W - 340 : 980 )); X0=300
grim -o HEADLESS-1 $OUT/t52-taskbar.png
# rows start at y=92, 64 px each; pills right aligned, the last ends at X0+CW-20
at $((X0 + CW - 40)) $((92 + 32)); sleep 0.6          # Right
check "position pill writes position = right" "grep -q '^position = right' $B"
check "bar moves to the right edge" "dump | grep $'^layer\txde-bar' | grep -q $'\t48\t720\t'"
at $((X0 + CW - 40)) $((92 + 64 + 32)); sleep 0.5     # Start left, apps centered
check "alignment pill keeps the module list" "grep -q '^layout = startleft ' $B && grep -q 'clock' $B"
at $((X0 + CW - 40)) $((92 + 128 + 32)); sleep 0.6    # Main display only
check "screens = main leaves one bar" "grep -q '^screens = main' $B && [ \$(dump | grep -c $'^layer\txde-bar') = 1 ]"
at $((X0 + CW - 40)) $((92 + 192 + 32)); sleep 0.4    # KDE style
check "menu style pill writes menu_style = kde" "grep -q '^menu_style = kde' $C"
f; grim -o HEADLESS-1 $OUT/t52-taskbar-set.png
# Display page: main display button on the second monitor
at 150 $((124 + 20)); sleep 0.4
at $((X0 + 300)) 200; sleep 0.3   # diagram: right tile is display 2 (HEADLESS-2) when it sits right
grim -o HEADLESS-1 $OUT/t52-display.png
at $((X0 + CW - 110)) $((92 + 200 + 12 + 16)); sleep 0.6
grep primary $C
check "Make this my main display writes primary" "grep -q '^primary = HEADLESS-2' $C"
check "the single bar follows the main display" "dump | grep $'^layer\txde-bar' | awk -F'\t' '{exit !(\$4>=1280)}'"
grim -o HEADLESS-1 $OUT/t52-display-main.png
ctl quit
summary

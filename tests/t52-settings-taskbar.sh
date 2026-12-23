# 5.3 Settings: Taskbar page (edge, alignment, screens), main display button, refresh stepper.
source /proj/tests/lib.sh
export XDE_HEADLESS_OUTPUTS=2
eval $(dbus-daemon --session --fork --print-address=1 | sed 's/^/export DBUS_SESSION_BUS_ADDRESS=/')
B=$XDG_CONFIG_HOME/xplora-de/bar.conf; C=$XDG_CONFIG_HOME/xplora-de/xde.conf
rm -f $B $C
xde_start
for i in $(seq 50); do [ "$(dump | grep -c '^layer.xde-bar')" -ge 2 ] && break; sleep 0.1; done
ctl cursor 400 300
/proj/build/xde-settings taskbar >/tmp/set.log 2>&1 &
check "Settings opens on the Taskbar page" "wait_win Settings"
sleep 0.6
grim -o HEADLESS-1 $OUT/t52-taskbar.png
press 803; sleep 0.3     # Right
check "position button writes position = right" "grep -q '^position = right' $B"
check "bar moves to the right edge" "dump | grep $'^layer\txde-bar' | grep -q $'\t44\t720\t'"
press 812; sleep 0.2     # Menu left, apps centered
check "alignment button keeps the module list" "grep -q '^layout = startleft ' $B && grep -q 'clock' $B"
press 821; sleep 0.3     # Main display only
check "screens = main leaves one bar" "grep -q '^screens = main' $B && [ \$(dump | grep -c $'^layer\txde-bar') = 1 ]"
grim -o HEADLESS-1 $OUT/t52-taskbar-set.png
# Display page: main display button on the second monitor
press 100; press 401
grim -o HEADLESS-1 $OUT/t52-display.png
press 446; sleep 0.3
grep primary $C
check "Make this my main display writes primary" "grep -q '^primary = HEADLESS-2' $C"
check "the single bar follows the main display" "dump | grep $'^layer\txde-bar' | awk -F'\t' '{exit !(\$4>=1280)}'"
grim -o HEADLESS-1 $OUT/t52-display-main.png
# Search in the header: typing filters the sidebar, Enter opens the first page found
ctl focus Settings; wtype wifi; sleep 0.4; grim -o HEADLESS-1 $OUT/t52-search.png
check "typing finds the page by its words" "[ \"\$(grep -c '^1[01][0-9] ' $XDE_SETTINGS_HITS)\" = 1 ] && grep -q '^102 ' $XDE_SETTINGS_HITS"
wtype -k Return; sleep 0.4
check "Enter opens it and the list is whole again" "grep -q '^600 \|^930 \|^910 \|^102 ' $XDE_SETTINGS_HITS && [ \"\$(grep -c '^1[01][0-9] ' $XDE_SETTINGS_HITS)\" = 13 ]"
grim -o HEADLESS-1 $OUT/t52-found.png
ctl quit
summary

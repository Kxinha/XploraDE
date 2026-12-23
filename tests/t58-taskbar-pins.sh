# Taskbar: pinned apps (launch, pin from the task menu, drag reorder, lock),
# Close window from the menu, auto hide, transparency.
source /proj/tests/lib.sh
eval $(dbus-daemon --session --fork --print-address=1 | sed 's/^/export DBUS_SESSION_BUS_ADDRESS=/')
export XDE_NO_DESKTOP=1
A=/tmp/.local/share/applications; mkdir -p $A
printf '[Desktop Entry]\nType=Application\nName=Pinned Test\nExec=foot --app-id=testpin -T Pinned sh -c "sleep 60"\nIcon=utilities-terminal\n' > $A/testpin.desktop
printf '[Desktop Entry]\nType=Application\nName=Other Test\nExec=foot --app-id=other -T Other sh -c "sleep 60"\n' > $A/other.desktop
B=$XDG_CONFIG_HOME/xplora-de/bar.conf
echo "taskpins = testpin.desktop;" > $B
xde_start
for i in $(seq 50); do dump | grep -q $'^layer\txde-bar' && break; sleep 0.1; done
sleep 0.5
geom(){ echo "geom /tmp/geom" > $XDG_RUNTIME_DIR/xde-bar.ctl; sleep 0.2; cat /tmp/geom; }
ent(){ geom | awk -F'\t' -v i="$1" '$1=="ent" && $2==i {print $'"${2:-3}"'}'; }
nent(){ geom | awk -F'\t' '$1=="taskbar" {print $6}'; }
lay(){ dump | awk -F'\t' -v key="$1" '$1=="layer" && $2==key {print $4,$5,$6,$7}'; }
click(){ ctl cursor "$1" "$2"; ctl press ${3:-0}; ctl release ${3:-0}; sleep 0.3; }
check "pinned app shows with no window" '[ "$(nent)" = 1 ] && [ "$(ent 0 5)" = "-" ] && [ "$(ent 0 4)" = 0 ]'
grim $OUT/t58-pin.png
click "$(ent 0)" 696
check "click on the pin launches the app" 'wait_win Pinned && sleep 0.3 && [ "$(ent 0 5)" = testpin ] && [ "$(nent)" = 1 ]'
foot --app-id=other -T Other sh -c 'sleep 60' & wait_win Other; sleep 0.4
check "other window follows the pins" '[ "$(nent)" = 2 ] && [ "$(ent 1 4)" = -1 ] && [ "$(ent 1 5)" = other ]'
click "$(ent 1)" 696 1
read X Y W H <<<"$(lay xde-taskmenu)"
geom | grep tmrow
check "right click opens the task menu" '[ -n "$X" ] && geom | grep -q $'"'"'^tmrow\t0\t.*\tPin to taskbar'"'"' && geom | grep -q "Close window"'
grim $OUT/t58-menu.png
click $((X + 40)) $((Y + 22))
cat $B; geom | grep -E "^(ent|taskbar)"
check "Pin to taskbar saves the desktop id" 'grep -q "^taskpins = testpin.desktop;other.desktop;" $B && [ "$(ent 1 4)" = 1 ]'
check "menu closed after the pick" '[ -z "$(lay xde-taskmenu)" ]'
# drag Other onto Pinned
X1=$(ent 1); X0=$(ent 0)
ctl cursor $X1 696; ctl press 0; ctl cursor $X0 696; ctl release 0; sleep 0.3
check "drag reorders the pins" 'grep -q "^taskpins = other.desktop;testpin.desktop;" $B && [ "$(ent 0 5)" = other ]'
sed -i '/^locked/d' $B; echo "locked = 1" >> $B; sleep 0.4
X1=$(ent 1); X0=$(ent 0)
ctl cursor $X1 696; ctl press 0; ctl cursor $X0 696; ctl release 0; sleep 0.3
check "locked taskbar ignores the drag" 'grep -q "^taskpins = other.desktop;testpin.desktop;" $B'
click "$(ent 0)" 696 1
read X Y W H <<<"$(lay xde-taskmenu)"
ROW=$(geom | awk -F'\t' '$1=="tmrow" && $4=="Close window" {print $3}')
click $((X + 40)) $((Y + ROW))
for i in $(seq 30); do [ -z "$(win Other)" ] && break; sleep 0.1; done
echo "menu at $X $Y row $ROW"; geom | grep -E "^(ent|taskbar)"; dump | grep "^win"
check "Close window closes it and the pin stays" '[ -z "$(win Other)" ] && [ "$(ent 0 4)" = 0 ] && [ "$(ent 0 5)" = - ]'
click "$(ent 0)" 696 2
check "middle click on a pin opens a new window" 'wait_win Other'
# auto hide
ctl cursor 640 300
echo "autohide = 1" >> $B; sleep 2.2
read X Y W H <<<"$(lay xde-bar)"
dump | grep layer; geom | grep -E "^(barsurf|taskbar)"
check "auto hide shrinks the bar to a strip" '[ "$H" = 2 ] && geom | grep -q $'"'"'^barsurf\t.*\t2\t1$'"'"''
ctl cursor 640 719; sleep 0.4
read X Y W H <<<"$(lay xde-bar)"
check "touching the edge brings it back" '[ "$H" = 44 ]'
ctl cursor 640 300; sleep 1.2
read X Y W H <<<"$(lay xde-bar)"
check "leaving hides it again" '[ "$H" = 2 ]'
BP=$(pgrep -x xde-bar); echo start > $XDG_RUNTIME_DIR/xde-bar.ctl; sleep 0.5
read X Y W H <<<"$(lay xde-bar)"
check "Start key reveals the bar" '[ "$H" = 44 ]'
check "and it is still the same bar" '[ "$BP" = "$(pgrep -x xde-bar)" ]'
echo start > $XDG_RUNTIME_DIR/xde-bar.ctl; sleep 0.3
sed -i '/^autohide/d' $B; echo "autohide = 0" >> $B; sleep 0.6
ctl cursor 640 300; sleep 0.3
grim -g '0,676 1280x44' /tmp/solid.png
P1=$(python3 /proj/tests/tools/px.py /tmp/solid.png 20 30)
echo "transparent = 1" >> $B; echo "opacity = 40" >> $B; sleep 0.6
grim -g '0,676 1280x44' /tmp/glass.png
P2=$(python3 /proj/tests/tools/px.py /tmp/glass.png 20 30)
echo "solid=$P1 glass=$P2"
check "transparent bar lets the background through" '[ "$P1" != "$P2" ] && geom | grep -q $'"'"'^taskbar\t0\t1\t40\t'"'"''
grim $OUT/t58-glass.png
# Settings rows
/proj/build/xde-settings taskbar >/tmp/set.log 2>&1 &
wait_win Settings; sleep 0.8
grim $OUT/t58-settings.png
ctl quit; wait $XDE_PID
summary

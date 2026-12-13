# 2.3 tray: StatusNotifierWatcher + host + dbusmenu, with real apps (CopyQ = Qt/KSNI, nm-applet = libappindicator).
source /proj/tests/lib.sh
eval $(dbus-daemon --session --fork --print-address=1 | sed 's/^/export DBUS_SESSION_BUS_ADDRESS=/')
xde_start
for i in $(seq 50); do dump | grep -q "^layer.xde-bar" && break; sleep 0.1; done
sleep 0.5
geom(){ echo "geom /tmp/geom" > $XDG_RUNTIME_DIR/xde-bar.ctl; sleep 0.25; cat /tmp/geom; }
g(){ geom | awk -F'\t' -v k=$1 -v c=$2 '$1==k{print $c}'; }
row(){ geom | awk -F'\t' -v l="$1" '$1=="tr"&&$4==l{print $3}'; }
lay(){ dump | grep $'^layer\t'$1; }
check "watcher owns org.kde.StatusNotifierWatcher" "busctl --user status org.kde.StatusNotifierWatcher >/dev/null 2>&1"
check "tray empty at start" "[ $(g tray 2) = 0 ]"
QT_QPA_PLATFORM=wayland copyq >/tmp/copyq.log 2>&1 &
nm-applet --indicator >/tmp/nma.log 2>&1 &
for i in $(seq 80); do [ "$(g tray 2)" = 2 ] && break; sleep 0.2; done
sleep 1
geom | grep -E "^t"
check "2 real apps registered (CopyQ + nm-applet)" "busctl --user get-property org.kde.StatusNotifierWatcher /StatusNotifierWatcher org.kde.StatusNotifierWatcher RegisteredStatusNotifierItems | grep -q '^as 2'"
check "nm-applet (Passive, no NetworkManager) hidden behind ^, CopyQ shown" "[ $(g tray 2) = 2 ] && geom | grep -q $'^ti\t0\t.*\t^\t' && geom | grep -qi $'^ti\t1\t.*copyq'"
check "CopyQ has its real icon" "geom | grep -i copyq | grep -q $'\t1$'"
grim $OUT/t23-bar.png
grim -g "1040,672 240x48" $OUT/t23-bar-zoom.png
VX=$(geom | awk -F'\t' '$1=="ti"&&$5=="^"{print $3}')
CX=$(geom | awk -F'\t' '$1=="ti"&&$5~/[Cc]opy[Qq]/{print $3}')
# left click on CopyQ = Activate = its main window shows up
ctl cursor $CX 696; ctl press 0; ctl release 0
check "left click activates CopyQ (window opens)" "wait_win CopyQ || dump | grep -qi $'^win\t.*copyq'"
dump | grep "^win" | head -3
# hidden icons flyout
ctl cursor $VX 696; ctl press 0; ctl release 0; sleep 0.6
IFS=$'\t' read _ _ _ OX OY OW OH _ <<<"$(lay xde-traymenu)"
geom | grep -E "^to"
check "^ opens hidden icons flyout ($OX,$OY ${OW}x$OH)" "[ -n \"$OW\" ] && [ $OW = 176 ] && [ $((OY+OH)) = 660 ]"
check "nm-applet icon found by IconName (hicolor PNG)" "geom | grep -q $'^toi\t0\t.*\t1$'"
grim $OUT/t23-hidden.png
IFS=$'\t' read _ _ IX IY _ <<<"$(geom | grep $'^toi\t0')"
ctl cursor $((OX+IX)) $((OY+IY)); ctl press 1; ctl release 1; sleep 1
geom | grep -E "^t[mr]"
check "right click in flyout opens nm-applet GTK dbusmenu" "[ -n \"\$(lay xde-traymenu)\" ] && geom | grep -q $'^tm'"
grim $OUT/t23-nm-menu.png
wtype -k Escape; sleep 0.3
check "Esc closes menu" "[ -z \"\$(lay xde-traymenu)\" ]"
ctl cursor $CX 696; ctl press 1; ctl release 1; sleep 1
IFS=$'\t' read _ _ _ MX MY MW MH _ <<<"$(lay xde-traymenu)"
geom | grep -E "^t[mr]"
check "right click opens CopyQ menu above the icon ($MX,$MY ${MW}x$MH)" "[ -n \"$MW\" ] && [ $((MY+MH)) = 660 ] && [ $((MX+MW/2-CX)) -le 1 ] && [ $((CX-MX-MW/2)) -le 12 ]"
grim $OUT/t23-menu.png
ctl cursor $((MX+40)) $((MY+$(row 'Show/Hide'))); sleep 0.2
grim $OUT/t23-menu-hover.png
for th in win11-dark dark; do echo "theme = $th" > $XDG_CONFIG_HOME/xplora-de/xde.conf; sleep 0.4; grim $OUT/t23-menu-$th.png; done
echo "theme = win11-light" > $XDG_CONFIG_HOME/xplora-de/xde.conf; sleep 0.3
ctl cursor $((MX+40)) $((MY+$(row 'Exit'))); ctl press 0; ctl release 0; sleep 0.3
check "menu closes after a click" "[ -z \"\$(lay xde-traymenu)\" ]"
wait_win "Exit? — CopyQ"; sleep 0.3; wtype -k Return   # CopyQ asks first
for i in $(seq 30); do pgrep -x copyq >/dev/null || break; sleep 0.2; done
check "dbusmenu Event: Exit really quits CopyQ" "! pgrep -x copyq >/dev/null"
sleep 0.5
check "item removed when app leaves the bus" "[ $(g tray 2) = 1 ] && busctl --user get-property org.kde.StatusNotifierWatcher /StatusNotifierWatcher org.kde.StatusNotifierWatcher RegisteredStatusNotifierItems | grep -q '^as 1'"
grim $OUT/t23-after-exit.png
BP=$(pgrep -x xde-bar)
check "bar still 1 thread" "[ $(ls /proc/$BP/task | wc -l) = 1 ]"
T0=$(awk '{print $14+$15}' /proc/$BP/stat); sleep 3; T1=$(awk '{print $14+$15}' /proc/$BP/stat)
check "bar idle 0 ticks with a tray item" "[ $T0 = $T1 ]"
summary

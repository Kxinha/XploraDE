# 5.3 taskbar on any edge, only on the main display, main display choice, Start on the left, wired network row.
source /proj/tests/lib.sh
eval $(dbus-daemon --session --fork --print-address=1 | sed 's/^/export DBUS_SESSION_BUS_ADDRESS=/')
export DBUS_SYSTEM_BUS_ADDRESS=$(dbus-daemon --session --fork --print-address=1)
python3 -m dbusmock --system --template networkmanager >/tmp/nm.log 2>&1 &
for i in $(seq 50); do busctl --system status org.freedesktop.NetworkManager >/dev/null 2>&1 && break; sleep 0.1; done
python3 /proj/tests/fakenm.py ethernet || echo ETHFAIL
export XDE_HEADLESS_OUTPUTS=2
B=$XDG_CONFIG_HOME/xplora-de/bar.conf; C=$XDG_CONFIG_HOME/xplora-de/xde.conf
xde_start
for i in $(seq 50); do [ $(dump | grep -c "^layer.xde-bar") = 2 ] && break; sleep 0.1; done
bars(){ dump | grep $'^layer\txde-bar'; }
bars
check "one bar per monitor by default" "[ \$(bars | wc -l) = 2 ]"
echo "screens = main" >> $B; sleep 0.5; bars
check "screens = main keeps one bar, on the monitor at 0,0" "[ \$(bars | wc -l) = 1 ] && bars | grep -q $'\t0\t672\t1280\t48'"
echo "primary = HEADLESS-2" >> $C; sleep 0.5; bars
check "primary = HEADLESS-2 moves it there" "[ \$(bars | wc -l) = 1 ] && bars | grep -q $'\t1280\t672\t1280\t48'"
U2(){ dump | grep $'^usable' ; }
sed -i '/^primary/d' $C; echo "primary = HEADLESS-1" >> $C; sleep 0.4
echo "position = top" >> $B; sleep 0.6; bars; dump | grep '^usable'
check "top edge: bar at y=0" "bars | grep -q $'\t0\t0\t1280\t48'"
grim -o HEADLESS-1 $OUT/t51-top.png
sed -i 's/^position.*/position = left/' $B; sleep 0.6; bars
check "left edge: 48 px column" "bars | grep -q $'\t0\t0\t48\t720'"
foot -T Um -w 500x260 sleep 60 & wait_win Um; sleep 0.3
ctl maximize Um; sleep 0.3
IFS=$'\t' read _ _ MX MY MW MH _ <<<"$(win Um)"
check "maximized window starts right of the bar ($MX,$MY ${MW}x$MH)" "[ $MX -ge 48 ] && [ $MW -le 1232 ]"
ctl restore Um
grim -o HEADLESS-1 $OUT/t51-left.png
# Start is the first tile of the centered group: 2 tiles (start + Um) -> y = (720-84)/2
ctl cursor 24 $(( (720-84)/2 + 20 )); ctl press 0; ctl release 0; sleep 0.4
IFS=$'\t' read _ _ _ SX SY SW SH _ <<<"$(dump | grep $'^layer\txde-start')"
check "Start menu opens beside a left bar ($SX,$SY)" "[ -n \"$SX\" ] && [ $SX -ge 48 ] && [ $SX -le 70 ]"
grim -o HEADLESS-1 $OUT/t51-left-menu.png
wtype -k Escape; sleep 0.2
sed -i 's/^position.*/position = right/' $B; sleep 0.6; bars
check "right edge" "bars | grep -q $'\t1232\t0\t48\t720'"
grim -o HEADLESS-1 $OUT/t51-right.png
sed -i 's/^position.*/position = bottom/' $B; echo "layout = startleft start windows icons bluetooth network sound clock bell" >> $B; sleep 0.6
grim -o HEADLESS-1 $OUT/t51-startleft.png
echo "geom /tmp/geom" > $XDG_RUNTIME_DIR/xde-bar.ctl; sleep 0.3
SXC=$(awk -F'\t' '$1=="module"&&$2=="start"{print $3}' /tmp/geom); WXC=$(awk -F'\t' '$1=="module"&&$2=="windows"{print $3}' /tmp/geom)
check "startleft: Start at the edge ($SXC), windows centered ($WXC)" "[ $SXC = 28 ] && [ $WXC -gt 600 ] && [ $WXC -lt 680 ]"
QX=$(awk -F'\t' '$1=="module"&&$2=="network"{print $3}' /tmp/geom)
ctl cursor $QX 696; ctl press 0; ctl release 0; sleep 0.5
grim -o HEADLESS-1 $OUT/t51-wired.png
grim -g "$((QX-40)),672 80x48" $OUT/t51-wired-icon.png
ctl quit
summary

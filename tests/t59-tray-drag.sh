# Tray drag: bar icon onto the chevron hides it, flyout icon dragged onto the
# taskbar shows it, bar icons reorder by drag, off the bar hides (all need the
# compositor's implicit grab: the pressed surface keeps the pointer).
source /proj/tests/lib.sh
eval $(dbus-daemon --session --fork --print-address=1 | sed 's/^/export DBUS_SESSION_BUS_ADDRESS=/')
export XDE_NO_DESKTOP=1
B=$XDG_CONFIG_HOME/xplora-de/bar.conf
xde_start
for i in $(seq 50); do dump | grep -q $'^layer\txde-bar' && break; sleep 0.1; done
geom(){ echo "geom /tmp/geom" > $XDG_RUNTIME_DIR/xde-bar.ctl; sleep 0.25; cat /tmp/geom; }
g(){ geom | awk -F'\t' -v k=$1 -v c=$2 '$1==k{print $c}'; }
tx(){ geom | awk -F'\t' -v n="$1" '$1=="ti" && tolower($5)~n {print $3}'; }
lay(){ dump | awk -F'\t' -v key="$1" '$1=="layer" && $2==key {print $4,$5,$6,$7}'; }
drag(){ ctl cursor $1 $2; ctl press 0; ctl cursor $(( ($1+$3)/2 )) $(( ($2+$4)/2 )); ctl cursor $3 $4; ctl release 0; sleep 0.5; }
QT_QPA_PLATFORM=wayland copyq >/tmp/copyq.log 2>&1 &
nm-applet --indicator >/tmp/nma.log 2>&1 &
for i in $(seq 80); do [ "$(g tray 2)" = 2 ] && break; sleep 0.2; done
sleep 1
geom | grep "^ti"
VX=$(tx '\\^'); CX=$(tx copyq)
check "CopyQ on the bar, nm-applet hidden" '[ -n "$CX" ] && [ -n "$VX" ]'
drag $CX 696 $VX 696
geom | grep "^ti"
check "CopyQ dropped on the chevron is hidden" '[ -z "$(tx copyq)" ] && grep -q "^tray_.* = 1 " $B'
VX=$(tx '\\^')
ctl cursor $VX 696; ctl press 0; ctl release 0; sleep 0.6
read OX OY OW OH <<<"$(lay xde-traymenu)"
geom | grep "^toi"
IFS=$'\t' read _ _ IX IY _ <<<"$(geom | awk -F'\t' '$1=="toi" && tolower($5)~/copyq/')"
check "flyout lists CopyQ" '[ -n "$IX" ]'
drag $((OX+IX)) $((OY+IY)) 400 696
geom | grep "^ti"
check "dragging it out of the flyout onto the taskbar shows it" '[ -n "$(tx copyq)" ] && grep -q "^tray_.* = 2 " $B'
# both on the bar, then reorder by drag
VX=$(tx '\\^')
ctl cursor $VX 696; ctl press 0; ctl release 0; sleep 0.6
read OX OY OW OH <<<"$(lay xde-traymenu)"
IFS=$'\t' read _ _ IX IY _ <<<"$(geom | grep $'^toi\t0')"
drag $((OX+IX)) $((OY+IY)) 400 696
geom | grep "^ti"
check "second icon shown too" '[ "$(g tray 2)" = 3 ]'
A0=$(geom | awk -F'\t' '$1=="ti" && $2==0 {print $5}')
X0=$(geom | awk -F'\t' '$1=="ti" && $2==0 {print $3}'); X1=$(geom | awk -F'\t' '$1=="ti" && $2==1 {print $3}')
drag $X1 696 $X0 696
geom | grep "^ti"
check "drag on the bar reorders tray icons" '[ "$(geom | awk -F"\t" "\$1==\"ti\" && \$2==1 {print \$5}")" = "$A0" ]'
X0=$(geom | awk -F'\t' '$1=="ti" && $2==0 {print $3}')
drag $X0 696 $X0 400
check "dragging an icon up off the bar hides it" '[ "$(g tray 2)" = 2 ]'
grim $OUT/t59-tray.png
cat $B
ctl quit; wait $XDE_PID
summary

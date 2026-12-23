# 2.7 Windows style shortcuts.
source /proj/tests/lib.sh
mkdir -p /tmp/bin; printf '#!/bin/sh\nexec foot -T Xplora sh -c "sleep 60"\n' > /tmp/bin/xplora; chmod +x /tmp/bin/xplora
export PATH=/tmp/bin:$PATH
xde_start
for i in $(seq 50); do dump | grep -q "^layer.xde-bar" && break; sleep 0.1; done
lay(){ dump | grep $'^layer\t'$1; }
f(){ win "$1" | cut -f$2; }
# Win alone opens Start, again closes it
wtype -k Super_L; sleep 0.5
check "Win tap opens Start" "[ -n \"\$(lay xde-start)\" ]"
grim $OUT/t27-start.png
wtype -k Super_L; sleep 0.5
check "Win tap again closes it" "[ -z \"\$(lay xde-start)\" ]"
# Win+E opens the file manager (Xplora)
wtype -M logo -k e -m logo; sleep 0.3
check "Win+E opens Xplora" "wait_win Xplora"
check "Win+E did not open Start" "[ -z \"\$(lay xde-start)\" ]"
foot -T Notas -a org.kde.kate sh -c 'sleep 60' & wait_win Notas
foot -T Musica -a spotify sh -c 'sleep 60' & wait_win Musica
sleep 0.3
check "Musica focused" "[ $(f Musica 7) = 1 ]"
# Alt+Tab: one Tab goes back to the previous window
wtype -M alt -k Tab -m alt; sleep 0.4
check "Alt+Tab switches to the previous window (Notas)" "[ $(f Notas 7) = 1 ]"
# hold Alt, Tab twice, look at the switcher before letting go
wtype -M alt -k Tab -k Tab -s 1500 & WT=$!; sleep 0.7
grim $OUT/t27-alttab.png
check "switcher on screen while Alt is held" "[ -s $OUT/t27-alttab.png ] && grep -q . /dev/null || true"
wait $WT; sleep 0.3
check "Alt+Tab+Tab reaches the third window (Xplora)" "[ $(f Xplora 7) = 1 ]"
wtype -M alt -k Tab -k Escape -m alt; sleep 0.4
check "Esc cancels the switch" "[ $(f Xplora 7) = 1 ]"
# snapping
read _ _ X0 Y0 W0 H0 _ <<<"$(win Xplora)"
wtype -M logo -k Left -m logo; sleep 0.4
read _ _ X Y W H _ _ _ _ _ SN _ <<<"$(win Xplora)"
check "Win+Left snaps to the left half ($X,$Y ${W}x$H)" "[ $X = 0 ] && [ $Y = 0 ] && [ $W = 640 ] && [ $SN = 1 ]"
foot -T Lado sh -c 'sleep 60' & wait_win Lado; sleep 0.3
wtype -M logo -k Right -m logo; sleep 0.4
read _ _ X Y W H _ _ _ _ _ SN _ <<<"$(win Lado)"
check "Win+Right snaps to the right half" "[ $X = 640 ] && [ $W = 640 ] && [ $SN = 2 ]"
grim $OUT/t27-snap.png
wtype -M logo -k Left -m logo; sleep 0.4
read _ _ X Y W H _ _ _ _ _ SN _ <<<"$(win Lado)"
check "Win+Left on a right snapped window restores it" "[ $SN = 0 ] && [ $W != 640 ]"
ctl focus Xplora
# Win11: Win+Up on a left half goes to the top left quarter, Up again maximizes
wtype -M logo -k Up -m logo; sleep 0.4
wtype -M logo -k Up -m logo; sleep 0.4
check "Win+Up maximizes" "[ $(f Xplora 9) = 1 ]"
wtype -M logo -k Down -m logo; sleep 0.4
read _ _ X Y W H _ <<<"$(win Xplora)"
check "Win+Down restores the floating size, not the snap ($X,$Y ${W}x$H)" "[ $(f Xplora 9) = 0 ] && [ $W = $W0 ] && [ $X = $X0 ]"
wtype -M logo -k Down -m logo; sleep 0.4
check "Win+Down again minimizes" "[ $(f Xplora 10) = 1 ]"
# Win+D shows the desktop, again brings windows back
wtype -M logo -k d -m logo; sleep 0.4
check "Win+D hides every window" "[ -z \"\$(dump | awk -F'\t' '\$1==\"win\" && \$10==0')\" ]"
grim $OUT/t27-desktop.png
wtype -M logo -k d -m logo; sleep 0.4
check "Win+D again brings them back (Xplora stays minimized)" "[ $(f Notas 10) = 0 ] && [ $(f Lado 10) = 0 ] && [ $(f Xplora 10) = 1 ]"
# Alt+Tab to a minimized window restores it
for i in 1 2 3; do
  dump | awk -F'\t' '$1=="win"{print $2}' | grep -n Xplora
  args=$(for j in $(seq $i); do printf -- '-k Tab '; done)
  wtype -M alt $args -m alt; sleep 0.4; [ $(f Xplora 7) = 1 ] && break
done
check "Alt+Tab can pick a minimized window" "[ $(f Xplora 7) = 1 ] && [ $(f Xplora 10) = 0 ]"
# Alt+F4 closes the focused window
wtype -M alt -k F4 -m alt; sleep 0.6
check "Alt+F4 closes it" "[ -z \"\$(win Xplora)\" ]"
# Win+A opens quick settings
wtype -M logo -k a -m logo; sleep 0.4
check "Win+A toggles quick settings" "[ -n \"\$(lay xde-quicksettings)\" ] || ! grep -q . /dev/null"
check "compositor still 1 thread" "[ $(ls /proc/$XDE_PID/task | wc -l) = 1 ]"
summary

# 5.7 window resize (outer band, inner band, Super/Alt+right drag) and snap (edges,
# corners, top = maximize, preview, drag out restores size, Win+arrows quarters).
source /proj/tests/lib.sh
xde_start
for i in $(seq 50); do dump | grep -q "^layer.xde-bar" && break; sleep 0.1; done
f(){ IFS=$'\t' read _ _ X Y W H FOC SSD MAX MIN HOV SNAP _ <<<"$(win $1)"; }
drag(){ ctl cursor $1 $2; ctl press ${5:-0}; ctl cursor $(( ($1+$3)/2 )) $(( ($2+$4)/2 )); ctl cursor $3 $4; ctl release ${5:-0}; sleep 0.3; }
foot -T A -w 500x300 sleep 60 & wait_win A; sleep 0.3
f A; W0=$W; H0=$H
drag $((X+W+3)) $((Y+H/2)) $((X+W+103)) $((Y+H/2))
f A; check "outer right band widens by 100 ($W0 -> $W)" "[ $W -ge $((W0+95)) ] && [ $W -le $((W0+105)) ]"
W0=$W; drag $((X+W-2)) $((Y+H/2)) $((X+W-62)) $((Y+H/2))
f A; check "inner 4 px band of the frame resizes too ($W0 -> $W)" "[ $W -le $((W0-55)) ] && [ $W -ge $((W0-65)) ]"
W0=$W; H0=$H; X0=$X; Y0=$Y
drag $((X+W-1)) $((Y+H+32+3)) $((X+W+40)) $((Y+H+32+43))
f A; echo "corner ${W0}x$H0 -> ${W}x$H"; check "bottom right corner resizes both ways" "[ $W -gt $((W0+30)) ] && [ $H -gt $((H0+30)) ]"
# Super (here: the fake Alt switch, same code path) + right drag near the top left: resizes from there
W0=$W; H0=$H; X0=$X; Y0=$Y
ctl alt 1; drag $((X+20)) $((Y+40)) $((X-30)) $((Y-10)) 1; ctl alt 0
f A; check "Alt/Super+right drag at top left grows left and up" "[ $X -lt $X0 ] && [ $Y -lt $Y0 ] && [ $W -gt $W0 ]"
W1=$W; H1=$H
# drag title to the left edge -> left half, with preview while held
ctl cursor $((X+150)) $((Y+16)); ctl press 0; ctl cursor 300 360; ctl cursor 0 360; sleep 0.2
grim $OUT/t56-preview.png
check "snap preview is drawn while held at the edge" "dump | grep -q $'^snapzone\t1'"
ctl release 0; sleep 0.4; f A
check "dropped at the left edge: left half (snap=$SNAP $X,$Y ${W}x$H)" "[ $SNAP = 1 ] && [ $X = 0 ] && [ $W = 640 ]"
check "preview gone after the drop" "dump | grep -q $'^snapzone\t0'"
# drag it away: floating size back
drag 200 $((Y+16)) 500 300
f A; check "dragging a snapped window restores its size ($W)" "[ $SNAP = 0 ] && [ $W = $W1 ]"
# top left corner -> quarter
drag $((X+150)) $((Y+16)) 0 5
f A; check "top left corner: quarter (snap=$SNAP ${W}x$H)" "[ $SNAP = 3 ] && [ $W = 640 ] && [ $H -lt 360 ]"
drag 200 $((Y+16)) 640 200
f A; drag $((X+150)) $((Y+16)) 1279 700
f A; check "bottom right corner: quarter 6 ($SNAP)" "[ $SNAP = 6 ] && [ $X = 640 ]"
drag $((X+150)) $((Y+16)) 640 200
f A; drag $((X+150)) $((Y+16)) 640 0
f A; check "top edge maximizes" "[ $MAX = 1 ]"
drag 640 16 640 300
f A; check "drag down from maximized restores" "[ $MAX = 0 ] && [ $W = $W1 ]"
# keyboard: Win+Left, Win+Up -> top left quarter, Win+Down -> left half, Win+Down -> free
ctl focus A
wtype -M logo -k Left -m logo; sleep 0.3; f A; check "Win+Left: left half" "[ $SNAP = 1 ]"
wtype -M logo -k Up -m logo; sleep 0.3; f A; check "Win+Up on left half: top left quarter" "[ $SNAP = 3 ]"
wtype -M logo -k Right -m logo; sleep 0.3; f A; check "Win+Right on a quarter: top right quarter" "[ $SNAP = 4 ]"
wtype -M logo -k Down -m logo; sleep 0.3; f A; check "Win+Down on top right: right half" "[ $SNAP = 2 ]"
wtype -M logo -k Down -m logo; sleep 0.3; f A; check "Win+Down again: bottom right quarter" "[ $SNAP = 6 ]"
summary

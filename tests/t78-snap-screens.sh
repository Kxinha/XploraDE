# Snap and magnet on three screens in a row: a border shared by two screens counts too
# (after a short stop, like KWin), window edges stick to the screen and to other windows,
# and Win+arrows carry a snapped window to the next screen.
source /proj/tests/lib.sh
export XDE_HEADLESS_OUTPUTS=3
xde_start
for i in $(seq 50); do [ "$(dump | grep -c $'^layer\txde-bar')" = 3 ] && break; sleep 0.1; done
f(){ IFS=$'\t' read _ _ X Y W H _ _ MAX _ _ SNAP _ <<<"$(win $1)"; }
zone(){ dump | awk -F'\t' '$1=="snapzone"{print $2}'; }
grab(){ f $1; ctl focus $1; ctl cursor $((X+150)) $((Y+16)); ctl press 0; }
foot -o resize-by-cells=no -T A -w 500x300 sleep 100 & wait_win A; carry A 1900 300; sleep 0.3
f A; check "A is on the middle screen ($X)" "[ $X -ge 1280 ] && [ $X -lt 2560 ]"; W0=$W; H0=$H

# --- borders between screens
grab A; echo "cursor 1900 300
cursor 1285 330
dump /tmp/now" > $XDE_CTL; sleep 0.1
check "shared left border: nothing while the mouse only passes" "grep -q $'^snapzone\t0' /tmp/now"
sleep 0.35; check "after a stop there: left half preview" "[ $(zone) = 1 ]"
grim $OUT/t78-shared.png
ctl release 0; sleep 0.3; f A
check "dropped: left half of the middle screen (snap=$SNAP $X ${W}x$H)" "[ $SNAP = 1 ] && [ $X = 1280 ] && [ $W = 640 ]"
grab A; ctl cursor 1900 300; ctl cursor 2550 330; sleep 0.4; ctl release 0; sleep 0.3; f A
check "shared right border: right half (snap=$SNAP $X)" "[ $SNAP = 2 ] && [ $X = 1920 ]"
grab A; ctl cursor 1900 300; ctl cursor 2550 600; sleep 0.4; ctl release 0; sleep 0.3; f A
check "low on the shared border: bottom right quarter (snap=$SNAP)" "[ $SNAP = 6 ] && [ $X = 1920 ]"
grab A; ctl cursor 1900 300; echo "cursor 1290 330
cursor 1200 330
cursor 900 330
release 0" > $XDE_CTL; sleep 0.5; f A
check "crossing quickly to the other screen snaps nothing (snap=$SNAP $X ${W}x$H)" "[ $SNAP = 0 ] && [ $X -lt 1280 ] && [ $W = $W0 ]"
grab A; ctl cursor 600 300; ctl cursor 15 330; Z=$(zone); ctl release 0; sleep 0.3; f A
check "outer border needs no stop, 20 px are enough (zone $Z)" "[ $Z = 1 ] && [ $SNAP = 1 ] && [ $X = 0 ]"
# top edge: maximizes on the screen of the mouse, even with most of the window on the other
grab A; ctl cursor 1700 300; ctl cursor 1300 200; ctl cursor 1300 2; sleep 0.2; ctl release 0; sleep 0.3; f A
check "top edge maximizes where the mouse is ($X ${W}, max $MAX)" "[ $MAX = 1 ] && [ $X = 1280 ]"
grab A; ctl cursor 1900 300; ctl release 0; sleep 0.3; f A
check "and dragging it down restores the size (${W}x$H)" "[ $MAX = 0 ] && [ $W = $W0 ] && [ $H = $H0 ]"

# --- magnet, moving
grab A; ctl cursor 1650 300; f A; D=$((1650-X)); ctl cursor $((1280+D+8)) 300; f A
check "8 px from the screen edge: sticks ($X)" "[ $X = 1280 ]"
ctl cursor $((1280+D+14)) 300; f A; check "14 px away: free ($X)" "[ $X = 1294 ]"
ctl cursor $((2560-W+D-7)) 300; f A; check "right side sticks too ($((X+W)))" "[ $((X+W)) = 2560 ]"
ctl cursor 1900 $((676-H-30+16+6)); f A; check "bottom sticks to the taskbar ($((Y+H+30)))" "[ $((Y+H+30)) = 676 ]"
ctl cursor $((1500+D)) 116; ctl release 0; f A
foot -T B -w 300x200 sleep 100 & wait_win B; carry B 2300 500; sleep 0.3
grab B; f B; f A; AX=$X; AR=$((X+W)); AY=$Y; f B; DB=150
ctl cursor $((AR+6+DB)) $((AY+16+5)); f B
check "B sticks to the right side of A and lines up on top ($X,$Y, A ends at $AR,$AY)" "[ $X = $AR ] && [ $Y = $AY ]"
grim $OUT/t78-magnet.png
ctl cursor $((AR+40+DB)) $((AY+16+5)); f B; check "40 px away it goes free ($X)" "[ $X = $((AR+40)) ]"
ctl release 0
# --- magnet, resizing: A's right side reaches B
f B; BX=$X; f A; ctl focus A; ctl cursor $((X+W+3)) $((Y+150)); ctl press 0; ctl cursor $((BX-10+3)) $((Y+150)); ctl cursor $((BX-6+3)) $((Y+150)); ctl release 0; sleep 0.3; f A
check "resized side sticks to the next window ($((X+W)) = $BX)" "[ $((X+W)) = $BX ]"
f A; ctl cursor $((X+100)) $((Y+H+30+3)); ctl press 0; ctl cursor $((X+100)) 660; ctl cursor $((X+100)) 672; ctl release 0; sleep 0.3; f A
check "and the bottom to the taskbar ($((Y+H+30)))" "[ $((Y+H+30)) = 676 ]"

# --- keyboard over the screens
key(){ wtype -M logo -k $1 -m logo; sleep 0.35; f A; }
ctl focus A; f A; W1=$W; X1=$X
key Left; check "Win+Left: left half of this screen ($X)" "[ $SNAP = 1 ] && [ $X = 1280 ]"
key Left; check "again: right half of the screen to the left ($X)" "[ $SNAP = 2 ] && [ $X = 640 ]"
key Right; check "Win+Right: back on the middle screen, left half ($X)" "[ $SNAP = 1 ] && [ $X = 1280 ]"
key Right; check "Win+Right on a left half: free, own size and place ($X ${W})" "[ $SNAP = 0 ] && [ $W = $W1 ] && [ $X = $X1 ]"
key Right; key Right; key Right; check "last screen reached ($X)" "[ $X -ge 2560 ]"
key Right; check "no screen beyond it: stays ($X)" "[ $X -ge 2560 ]"
summary

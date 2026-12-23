# Pointer lock and confine, relative motion: what 3D games need.
source /proj/tests/lib.sh
C=/proj/build/xde-inputclient
xde_start
cur(){ dump | awk -F'\t' '$1=="cursor"{print $2","$3}'; }
foot -T OTHER -w 200x120 sleep 90 & wait_win OTHER
$C lock GAME 100 50 >$OUT/g.log & GP=$!; wait_win GAME
IFS=$'\t' read _ _ X Y _ <<<"$(win GAME)"
ctl focus GAME; ctl cursor $((X+150)) $((Y+100))
check "pointer locked over the game" "grep -q ^locked $OUT/g.log"
: >$OUT/g.log; P0=$(cur)
ctl move 300 0; ctl move 7 -3
check "cursor stays put while locked ($P0 $(cur))" "[ $P0 = $(cur) ]"
check "game gets the relative motion" "grep -q '^rel 300.0 0.0' $OUT/g.log && grep -q '^rel 7.0 -3.0' $OUT/g.log"
check "no absolute motion while locked" "! grep -q ^motion $OUT/g.log"
ctl press 0; ctl release 0
check "clicks still reach the game" "grep -q 'button 272 1' $OUT/g.log && grep -q 'button 272 0' $OUT/g.log"
# focus elsewhere frees the mouse
ctl focus OTHER
check "another window active: unlocked" "grep -q ^unlocked $OUT/g.log"
P0=$(cur); ctl move -10 0
check "mouse free again ($P0 $(cur))" "[ $P0 != $(cur) ]"
: >$OUT/g.log; ctl focus GAME; ctl cursor $((X+150)) $((Y+100))
check "back in the game: locked again" "grep -q ^locked $OUT/g.log"
# the game unlocks: cursor goes to its hint
kill -USR1 $GP; sleep 0.3
check "unlock puts the cursor at the game's hint ($(cur))" "[ $(cur) = $((X+100)),$((Y+50)) ]"
kill -USR2 $GP; sleep 0.3; : >$OUT/g.log
# game dies while locked
kill -9 $GP; sleep 0.3; P0=$(cur); ctl move -20 5
check "game crash gives the mouse back ($P0 $(cur))" "[ $P0 != $(cur) ] && kill -0 $XDE_PID"
# oneshot
$C once ONCE >$OUT/o.log & OP=$!; wait_win ONCE; IFS=$'\t' read _ _ X Y _ <<<"$(win ONCE)"
ctl focus ONCE; ctl cursor $((X+20)) $((Y+20)); ctl focus OTHER; ctl focus ONCE; ctl cursor $((X+30)) $((Y+30))
check "oneshot locks only once" "[ $(grep -c ^locked $OUT/o.log) = 1 ] && [ $(grep -c ^unlocked $OUT/o.log) = 1 ]"
kill $OP; sleep 0.2
# confine
$C confine CONF >$OUT/c.log & CP=$!; wait_win CONF; IFS=$'\t' read _ _ X Y _ <<<"$(win CONF)"
ctl focus CONF; ctl cursor $((X+150)) $((Y+100))
check "confined" "grep -q ^confined $OUT/c.log"
ctl move 5 5; check "moves freely inside ($(cur))" "[ $(cur) = $((X+155)),$((Y+105)) ]"
ctl move 900 0; ctl move 0 900; IFS=, read CX CY <<<"$(cur)"
check "cannot leave the window ($CX,$CY)" "[ $CX -le $((X+300)) ] && [ $CX -ge $((X+295)) ] && [ $CY -le $((Y+200)) ] && [ $CY -ge $((Y+195)) ]"
check "relative motion also while confined" "grep -q '^rel 900.0 0.0' $OUT/c.log"
kill $CP; sleep 0.2
# X11 game through Xwayland: hides the cursor and warps it back to the center on every move
export XDE_XWAYLAND_NOGL=/proj/data/xwayland/xde-xwayland-nogl DISPLAY=$(tr "\0" "\n" </proc/$(pgrep -x xde-bar)/environ | sed -n 's/^DISPLAY=//p')
/proj/build/xde-xwin xgame XGAME look size 600x400 >$OUT/x.log & XP=$!; wait_win XGAME; IFS=$'\t' read _ _ X Y _ <<<"$(win XGAME)"
ctl focus XGAME; ctl cursor $((X+320)) $((Y+240)); sleep 1.3; ctl move 3 0; sleep 0.2; : >$OUT/x.log; P0=$(cur)
for i in 1 2 3 4 5 6 7 8; do ctl move 150 0; done
SUM=$(tr -d '\0' <$OUT/x.log | awk '/^look/{s+=$2}END{print s+0}')
check "X11 game turns the camera past the screen edge ($SUM of 1200 px)" "[ $SUM -ge 1190 ] && [ $SUM -le 1210 ]"
check "and the real cursor did not walk away ($P0 $(cur))" "[ $P0 = $(cur) ]"
kill $XP; sleep 0.3; P0=$(cur); ctl move -30 0; check "mouse free after the X11 game ends" "[ $P0 != $(cur) ]"
# the lock screen always wins
$C confine CONF >$OUT/c.log & CP=$!; wait_win CONF; IFS=$'\t' read _ _ X Y _ <<<"$(win CONF)"; ctl focus CONF
ctl cursor $((X+150)) $((Y+100)); /proj/build/xde-lock >/dev/null 2>&1 & sleep 1.2
check "lock screen frees the mouse" "grep -q ^unconfined $OUT/c.log"
summary

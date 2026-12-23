# Step 1.3: server side decorations, buttons, title drag, edge resize, themes.
source /proj/tests/lib.sh
export XDE_HEADLESS_SIZE=1280x720
xde_start
f(){ IFS=$'\t' read -r _ _ X Y W H FOC SSD MAX MIN HOV _ <<<"$(win "$1")"; }
click(){ ctl cursor $1 $2; ctl press 0; ctl release 0; }
foot -T A -w 500x300 sleep 60 & wait_win A
foot -T B -w 400x250 sleep 60 & wait_win B
f A; check "A uses server side title bar" "[ $SSD = 1 ]"
# hover detection on close
f B; ctl cursor $((X+W-20)) $((Y+16)); f B
check "hover close detected" "[ $HOV = 2 ]"
# title drag moves B by +100,+50
f B; X0=$X; Y0=$Y
ctl cursor $((X+60)) $((Y+16)); ctl press 0; ctl cursor $((X+160)) $((Y+66)); ctl release 0
f B; check "title drag ($X0,$Y0)->($X,$Y)" "[ $X = $((X0+100)) ] && [ $Y = $((Y0+50)) ]"
# maximize button
click $((X+W-42)) $((Y+16)); sleep 0.4; f B
check "maximize button ${W}x${H} at $X,$Y" "[ $MAX = 1 ] && [ $X = 0 ] && [ $Y = 0 ] && [ $W = 1280 ] && [ $H = $((720-44-30)) ]"
grim $OUT/t13-max.png
# restore by clicking the same button again
click $((1280-42)) 16; sleep 0.4; f B
check "restore button back to $X,$Y" "[ $MAX = 0 ] && [ $X = $((X0+100)) ] && [ $Y = $((Y0+50)) ]"
# double click on title maximizes
ctl cursor $((X+60)) $((Y+16)); ctl press 0; ctl release 0; ctl press 0; ctl release 0; sleep 0.4; f B
check "double click title maximizes" "[ $MAX = 1 ]"
click 60 16; sleep 0.05; ctl press 0; ctl release 0; sleep 0.4; f B
check "double click again restores" "[ $MAX = 0 ]"
# press on close, move away, release: must NOT close
f B; ctl cursor $((X+W-20)) $((Y+16)); ctl press 0; ctl cursor $((X+W/2)) $((Y+150)); ctl release 0; sleep 0.3
check "close cancelled by moving away" "[ -n \"\$(win B)\" ]"
# edge resize from the bottom right outside band (+80,+40)
f B; W0=$W; H0=$H
ctl cursor $((X+W+3)) $((Y+30+H+3)); ctl press 0; ctl cursor $((X+W+83)) $((Y+30+H+43)); ctl release 0; sleep 0.4; f B
check "edge resize ${W0}x${H0}->${W}x${H}" "[ $W -ge $((W0+70)) ] && [ $H -ge $((H0+30)) ]"
# minimize hides and focuses A, restore brings it back
f B; click $((X+W-70)) $((Y+16)); sleep 0.3; f B; MB=$MIN; f A
check "minimize hides B and focuses A" "[ $MB = 1 ] && [ $FOC = 1 ]"
ctl restore B; f B
check "restore B" "[ $MIN = 0 ] && [ $FOC = 1 ]"
# theme switch live
echo "theme = white" > $XDG_CONFIG_HOME/xplora-de/xde.conf; sleep 0.4
check "live theme switch" "dump | grep -q '^theme.white'"
echo "theme = ../../etc/passwd" > $XDG_CONFIG_HOME/xplora-de/xde.conf; sleep 0.4
check "bad theme name falls back" "dump | grep -q '^theme.dark' && kill -0 $XDE_PID"
# names of the themes up to 0.7.1
echo "theme = win11-light" > $XDG_CONFIG_HOME/xplora-de/xde.conf; sleep 0.4
check "win11-light of an old config becomes white" "dump | grep -q '^theme.white'"
echo "theme = win11-dark" > $XDG_CONFIG_HOME/xplora-de/xde.conf; sleep 0.4
check "win11-dark becomes dark" "dump | grep -q '^theme.dark'"
# close button
f B; click $((X+W-14)) $((Y+16)); sleep 0.5
check "close button closes B" "[ -z \"\$(win B)\" ]"
ctl quit; wait $XDE_PID; check "clean exit" "[ $? = 0 ]"
summary

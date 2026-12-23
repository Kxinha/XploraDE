# Virtual desktops: switch, carry, focus, taskbar, dialogs, fewer desktops, fullscreen.
source /proj/tests/lib.sh
xde_start
f(){ IFS=$'\t' read _ _ X Y W H FOC _ MAX MIN _ SNAP WS <<<"$(win "$1")"; }
ws(){ dump | awk -F'\t' '$1=="ws"{print $2"/"$3}'; }
bar(){ echo "geom /tmp/geom" > $XDG_RUNTIME_DIR/xde-bar.ctl; sleep 0.25; grep -c "^ent" /tmp/geom; }
px(){ grim -g "$1,$2 1x1" /tmp/p.png; python3 /proj/tests/tools/px.py /tmp/p.png 0 0; }
key(){ wtype "$@"; sleep 0.3; }
for i in $(seq 50); do dump | grep -q "^layer.xde-bar" && break; sleep 0.1; done; sleep 0.4
check "4 desktops, first one active ($(ws))" "[ $(ws) = 1/4 ]"
foot -T A -w 500x300 sleep 90 & wait_win A; f A; AX=$((X+250)); AY=$((Y+150)); IN=$(px $AX $AY)
E0=$(bar)
key -M logo -M ctrl -k Right -m ctrl -m logo
check "Win+Ctrl+Right goes to 2 ($(ws))" "[ $(ws) = 2/4 ]"
check "window of desktop 1 is not on screen ($IN -> $(px $AX $AY))" "[ '$IN' != '$(px $AX $AY)' ]"
f A; check "and not active" "[ $FOC = 0 ] && [ $WS = 1 ]"
check "taskbar lists only this desktop ($E0 -> $(bar))" "[ $E0 = 1 ] && [ $(bar) = 0 ]"
foot -T B -w 500x300 sleep 90 & wait_win B; f B; check "new window opens on desktop 2 and is active" "[ $WS = 2 ] && [ $FOC = 1 ]"
key -M alt -k Tab -m alt; f B; check "Alt+Tab stays on this desktop" "[ $FOC = 1 ] && [ $(ws) = 2/4 ]"
key -M logo -M ctrl -M shift -k Right -m shift -m ctrl -m logo; f B
check "Shift takes the window along ($WS $(ws))" "[ $WS = 3 ] && [ $FOC = 1 ] && [ $(ws) = 3/4 ]"
key -M logo -M ctrl -k 1 -m ctrl -m logo; f A
check "Win+Ctrl+1 jumps, the window there gets the focus" "[ $(ws) = 1/4 ] && [ $FOC = 1 ]"
key -M logo -M ctrl -k Left -m ctrl -m logo; check "stops at the first" "[ $(ws) = 1/4 ]"
key -M logo -k d -m logo; f B; check "Win+D leaves other desktops alone" "[ $MIN = 0 ]"
key -M logo -k d -m logo
ctl focus B; check "activating a window goes to its desktop" "[ $(ws) = 3/4 ]"
/proj/build/xde-gameclient --title GAME --seconds 40 >/dev/null 2>&1 & wait_win GAME; sleep 0.3
ctl ws 1; check "fullscreen game left behind does not cover this desktop" "! dump | grep -q $'^game\t.*\tGAME'"
f A; ctl cursor $AX $AY; ctl press 0; ctl release 0; f A; check "clicks reach the window here, not the game" "[ $FOC = 1 ]"
echo "workspaces = 2" >> $XDG_CONFIG_HOME/xplora-de/xde.conf; sleep 0.4; f B
check "fewer desktops: windows move to the last one ($WS $(ws))" "[ $WS = 2 ] && [ $(ws) = 1/2 ]"
# drag a window across
f A; ctl cursor $((X+100)) $((Y+10)); ctl press 0; ctl cursor $((X+140)) $((Y+40)); ctl ws 2; ctl release 0; f A
check "a window being dragged comes along" "[ $WS = 2 ] && [ $(ws) = 2/2 ]"
check "xde alive" "kill -0 $XDE_PID"
summary

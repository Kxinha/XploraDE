# Step 1.1: open, focus, move, resize, close windows.
source /proj/tests/lib.sh
export XDE_HEADLESS_SIZE=1280x720
xde_start
check "compositor socket" "[ -S $XDG_RUNTIME_DIR/wayland-0 ]"
foot -T A -w 500x300 -o font=DejaVuSansMono:size=10 sh -c 'sleep 60' & 
wait_win A; check "window A mapped" "[ -n \"\$(win A)\" ]"
foot -T B -w 400x250 sh -c 'sleep 60' &
wait_win B; check "window B mapped" "[ -n \"\$(win B)\" ]"
check "B focused after map" "[ \$(win B | cut -f7) = 1 ]"
ctl focus A
check "focus A" "[ \$(win A | cut -f7) = 1 ] && [ \$(win B | cut -f7) = 0 ]"
# Alt+left drag moves A by (+200,+100)
read _ _ AX AY AW AH _ <<<"$(win A)"
ctl cursor $((AX+50)) $((AY+50)); ctl alt 1; ctl press 0
ctl cursor $((AX+250)) $((AY+150)); ctl release 0; ctl alt 0
read _ _ NX NY _ _ _ <<<"$(win A)"
check "alt-drag move ($AX,$AY)->($NX,$NY)" "[ $NX = $((AX+200)) ] && [ $NY = $((AY+100)) ]"
# Alt+right drag resizes A by (+150,+80)
ctl cursor $((NX+AW-10)) $((NY+AH-10)); ctl alt 1; ctl press 1
ctl cursor $((NX+AW+140)) $((NY+AH+70)); ctl release 1; ctl alt 0
sleep 0.4
read _ _ _ _ RW RH _ <<<"$(win A)"
check "alt-drag resize ${AW}x${AH}->${RW}x${RH}" "[ $RW -ge $((AW+120)) ] && [ $RH -ge $((AH+60)) ]"
# click on B focuses B
read _ _ BX BY _ _ _ <<<"$(win B)"
ctl cursor $((BX+20)) $((BY+60)); ctl press 0; ctl release 0

check "click focuses B" "[ \$(win B | cut -f7) = 1 ]"
grim $OUT/t11.png && check "screenshot" "[ -s $OUT/t11.png ]"
ctl close B; sleep 0.5
check "close B" "[ -z \"\$(win B)\" ]"
check "A still there" "[ -n \"\$(win A)\" ]"
ctl quit; wait $XDE_PID; check "clean exit" "[ $? = 0 ]"
summary

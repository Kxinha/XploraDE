# Three displays, including the compatibility copy path on the third.
source /proj/tests/lib.sh
export XDE_HEADLESS_OUTPUTS=3 XDE_HEADLESS_COPY=HEADLESS-3
xde_start
sleep 0.7
check "three bars" '[ "$(dump | grep -c "^layer.xde-bar")" = 3 ]'
grim -o HEADLESS-1 /tmp/native.png
grim -o HEADLESS-3 /tmp/copy.png
check "copy displays the same pixels" 'cmp /tmp/native.png /tmp/copy.png'
ctl cursor 3100 400
TEST_CSD=1 /proj/build/xde-gameclient --windowed --title Browser --seconds 4 >/tmp/browser 2>&1 & BP=$!
wait_win Browser; carry Browser 3100 400
check "client frame with shadow has no extra title" 'win Browser | awk -F"\t" '\''$3>=2560 && $5==608 && $6==454 && $8==0 {ok=1} END{exit !ok}'\'''
grim -o HEADLESS-3 "$OUT/t48-csd.png"
check "the copy follows damage on screen 3" '! cmp -s /tmp/copy.png "$OUT/t48-csd.png"'
wait $BP
foot -T Third -w 500x250 sleep 60 >/tmp/foot.log 2>&1 &
wait_win Third; carry Third 3000 300
ctl maximize Third
ctl cursor 400 300
/proj/build/xde-settings display identify >/tmp/setting 2>&1 &
wait_win Settings
sleep 0.5
check "three identify overlays" '[ "$(dump | grep -c "^layer.xde-identify")" = 3 ]'
sleep 3
IFS=$'\t' read _ _ X Y W H _ <<<"$(win Settings)"
grim -o HEADLESS-1 "$OUT/t48-display.png"
# 400+i = tile in the diagram, 443 = rotate, 441 = Apply
press 402
press 443
grim -o HEADLESS-1 "$OUT/t48-portrait.png"
press 441
sleep 0.5
dump | grep -E "^output|^layer.xde-bar"
check "only third rotated to portrait" 'dump | grep -q "^output.HEADLESS-3.2560.0.720.1280$"'
check "bar follows portrait width and height" 'dump | grep -q "^layer.xde-bar.2.2560.1236.720.44.1"'
check "maximized window fits the portrait screen" 'win Third | grep -q "^win.Third.2560.0.720.1206."'
conf=$XDG_CONFIG_HOME/xplora-de/outputs.conf
check "transform saved" 'grep -q "^HEADLESS-3 .* 1 1$" "$conf"'
# Return to landscape and drag display 3 underneath display 2.
for i in 1 2 3; do press 443; done
spot 401; TX=$SX; TY=$SY; spot 402; ctl cursor $SX $SY; ctl press 0; ctl cursor $TX $((TY+95)); ctl release 0
grim -o HEADLESS-1 "$OUT/t48-stacked.png"
press 441
sleep 0.4
dump | grep '^output'
check "display 3 below display 2" 'dump | grep -q "^output.HEADLESS-3.1280.720.1280.720$"'
check "maximized window follows the moved connector" 'win Third | grep -q "^win.Third.1280.720.1280.646."'
press 443
press 441
sleep 0.4
check "portrait in second row" 'dump | grep -q "^output.HEADLESS-3.1280.720.720.1280$"'
ctl quit; wait $XDE_PID
xde_start; sleep 1
check "stacked portrait restored at login" 'dump | grep -q "^output.HEADLESS-3.1280.720.720.1280$"'
check "three bars after login" '[ "$(dump | grep -c "^layer.xde-bar")" = 3 ]'
ctl quit; wait $XDE_PID
sed -i 's/^HEADLESS-1 .*/HEADLESS-1 1280 720 0 1.000 0 0 0 0/' "$conf"
xde_start; sleep 1
check "saved off even when detected first" 'dump | grep -q "^output.HEADLESS-1.0.0.0.0$" && [ "$(dump | grep -c "^layer.xde-bar")" = 2 ]'
ctl quit; wait $XDE_PID
summary

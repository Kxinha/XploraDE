# Display settings: connector names in the diagram, Identify shows the number on every monitor.
source /proj/tests/lib.sh
export PATH=/proj/build:$PATH
xde_start
for i in $(seq 50); do dump | grep -q "^layer.xde-bar" && break; sleep 0.1; done
ctl output add 1920x1080; sleep 0.5
xde-settings display identify > $OUT/t47-set.log 2>&1 &
wait_win Settings; sleep 0.8
check "Identify puts one overlay per monitor" '[ "$(dump | grep -c "^layer.xde-identify")" = 2 ]'
grim $OUT/t47-identify.png
sleep 3
check "overlays go away after 3 s" '[ "$(dump | grep -c "^layer.xde-identify")" = 0 ]'
grim $OUT/t47-display.png
summary

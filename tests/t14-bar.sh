# 1.4 taskbar: layer-shell exclusive zone, foreign-toplevel list, Win11 click behavior, clock, themes.
source /proj/tests/lib.sh
xde_start
for i in $(seq 50); do dump | grep -q "^layer.xde-bar" && break; sleep 0.1; done
IFS=$'\t' read _ NS L X Y W H M <<<"$(dump | grep "^layer.xde-bar")"
check "bar mapped at bottom ($X,$Y ${W}x$H)" "[ '$NS' = xde-bar ] && [ $Y = 672 ] && [ $W = 1280 ] && [ $H = 48 ] && [ $M = 1 ]"
IFS=$'\t' read _ _ UX UY UW UH <<<"$(dump | grep '^usable')"
check "usable area excludes bar (${UW}x$UH)" "[ $UW = 1280 ] && [ $UH = 672 ]"
grim $OUT/t14-empty.png
foot -T Um -a org.xplora.Um -w 500x260 sleep 60 & wait_win Um
foot -T Dois -a dois -w 500x260 sleep 60 & wait_win Dois
foot -T Tres -a tres -w 500x260 sleep 60 & wait_win Tres
sleep 0.3
f(){ win "$1" | awk -F'\t' -v c=$2 '{print $c}'; }
# 1 start + 3 windows, 40 px tiles, 4 px gaps, centered
X0=$(( (1280 - (4*40+3*4)) / 2 )); item(){ echo $((X0 + $1*44 + 20)) 696; }
grim $OUT/t14-three.png
check "Tres focused after open" "[ $(f Tres 7) = 1 ]"
ctl cursor $(item 3); ctl press 0; ctl release 0; sleep 0.2
check "click active item minimizes" "[ $(f Tres 10) = 1 ]"
ctl cursor $(item 3); ctl press 0; ctl release 0; sleep 0.2
check "click minimized item restores + focuses" "[ $(f Tres 10) = 0 ] && [ $(f Tres 7) = 1 ]"
ctl cursor $(item 1); ctl press 0; ctl release 0; sleep 0.2
check "click inactive item focuses it" "[ $(f Um 7) = 1 ] && [ $(f Tres 7) = 0 ]"
ctl cursor $(item 2); sleep 0.2; grim $OUT/t14-hover.png
ctl maximize Um; sleep 0.2
IFS=$'\t' read _ _ MX MY MW MH _ <<<"$(win Um)"
check "maximized stays above bar (${MW}x$MH at $MX,$MY)" "[ $MY = 0 ] && [ $((MY+MH)) -le 672 ]"
ctl restore Um
ctl close Dois; sleep 0.4
check "closed window leaves list" "[ -z \"$(win Dois)\" ]"
for th in win11-light win11-dark dark; do echo "theme = $th" > $XDG_CONFIG_HOME/xplora-de/xde.conf; sleep 0.4; grim $OUT/t14-$th.png; done
BP=$(pgrep -x xde-bar)
check "bar idle threads = 1" "[ $(ls /proc/$BP/task | wc -l) = 1 ]"
T0=$(awk '{print $14+$15}' /proc/$BP/stat); sleep 3; T1=$(awk '{print $14+$15}' /proc/$BP/stat)
check "bar idle CPU 0 ticks in 3 s" "[ $T0 = $T1 ]"
kill -9 $BP; sleep 0.05; dump >/tmp/dead
check "compositor survives bar crash" "kill -0 $XDE_PID && ! grep -q '^layer' /tmp/dead"
IFS=$'\t' read _ _ UX UY UW UH <<<"$(grep '^usable' /tmp/dead)"
check "usable area back to full screen while it is away" "[ $UH = 720 ]"
for i in $(seq 40); do dump | grep -q '^layer.xde-bar' && break; sleep 0.1; done
check "bar comes back and takes its space again" "dump | grep -q '^layer.xde-bar' && dump | grep '^usable' | grep -q '672$'"
ctl quit
summary

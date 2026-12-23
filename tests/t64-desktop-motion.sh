# 6.4 mouse over the wallpaper: the shell (desktop icons) must not wake up for every
# motion event of a fast mouse, but a click right after moving still lands exactly.
source /proj/tests/lib.sh
export HOME=/tmp/home; rm -rf $HOME; mkdir -p $HOME/Desktop $HOME/.config
export XDG_DATA_HOME=/tmp/data XDG_DATA_DIRS=/usr/share PATH=/proj/build:$PATH
echo a > $HOME/Desktop/aaa.txt; echo b > $HOME/Desktop/bbb.txt
xde_start
for i in $(seq 50); do dump | grep -q "^layer.xde-bar" && break; sleep 0.1; done
bctl(){ echo "$*" > $XDG_RUNTIME_DIR/xde-bar.ctl; sleep 0.25; }
geom(){ rm -f /tmp/g; bctl geom /tmp/g; for i in $(seq 20); do [ -s /tmp/g ] && break; sleep 0.05; done; cat /tmp/g; }
ixy(){ geom | awk -F'\t' -v n="$1" '$1=="ditem"&&$3==n{print $5" "$6}'; }
sel(){ geom | awk -F'\t' -v n="$1" '$1=="ditem"&&$3==n{print $7}'; }
sleep 0.5; BAR=$(pgrep -x xde-bar)
wakes(){ awk '/^voluntary_ctxt/{print $2}' /proc/$BAR/status; }
ctl cursor 640 300; sleep 0.3
W0=$(wakes); T0=$(date +%s%N)
for i in $(seq 400); do echo "cursor $((500 + i % 200)) $((250 + i % 97))" > $XDE_CTL; sleep 0.003; done
MS=$(( ($(date +%s%N) - T0) / 1000000 )); sleep 0.1; W=$(( $(wakes) - W0 ))
echo "400 motions in $MS ms woke the shell $W times"
check "shell wakes at most about once per 16 ms, not per motion" '[ $W -le $((MS / 16 + 12)) ] && [ $W -lt 250 ]'
check "shell still follows the mouse" '[ $W -ge $((MS / 40)) ]'
read X Y <<<"$(ixy aaa.txt)"; read X2 Y2 <<<"$(ixy bbb.txt)"
# move and click with no pause: the held back position must reach the shell before the button
{ echo "cursor 600 300"; echo "cursor 601 300"; echo "cursor $X $Y"; echo "press 0"; echo "release 0"; } > $XDE_CTL; sleep 0.3
check "click right after moving selects the icon under the mouse" '[ "$(sel aaa.txt)" = 1 ]'
{ echo "cursor $((X2 + 1)) $Y2"; echo "cursor $X2 $Y2"; echo "press 0"; echo "release 0"; } > $XDE_CTL; sleep 0.3
check "next icon too" '[ "$(sel bbb.txt)" = 1 ] && [ "$(sel aaa.txt)" = 0 ]'
# rubber band: with the button down every motion goes through
ctl cursor 700 500; { echo "press 0"; for i in $(seq 0 20 680); do echo "cursor $((700 - i)) $((500 - i * 480 / 680))"; done; } > $XDE_CTL; sleep 0.3
ctl release 0
check "rubber band selects both icons" '[ "$(sel aaa.txt)" = 1 ] && [ "$(sel bbb.txt)" = 1 ]'
summary

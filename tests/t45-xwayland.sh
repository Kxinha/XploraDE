# 4.5 X11 apps via lazy Xwayland: nothing runs until an X client connects.
source /proj/tests/lib.sh
export XDE_XWAYLAND_NOGL=/proj/data/xwayland/xde-xwayland-nogl
xde_start
for i in $(seq 50); do dump | grep -q "^layer.xde-bar" && break; sleep 0.1; done
sleep 1
check "no Xwayland while no X app runs" "! pgrep -x Xwayland >/dev/null"
export DISPLAY=$(tr "\0" "\n" </proc/$(pgrep -x xde-bar)/environ | sed -n 's/^DISPLAY=//p')
check "DISPLAY exported for the session" "[ -n \"$DISPLAY\" ]"
check "bar inherits DISPLAY" "tr '\0' '\n' </proc/$(pgrep -x xde-bar)/environ | grep -q ^DISPLAY=:"
rm -f /tmp/xt
xterm -T XJanela -geometry 80x20 -e sh -c 'cat > /tmp/xt' & XT=$!
wait_win XJanela; sleep 0.5
W=$(win XJanela); echo "$W"
tr "\0" " " </proc/$(pgrep -x Xwayland)/cmdline > /tmp/xwcmd
check "X window gets mapped as a normal window" "[ -n \"$W\" ] && pgrep -x Xwayland >/dev/null"
check "X window is focused and framed (ssd)" "[ \"$(echo "$W" | cut -f7)\" = 1 ] && [ \"$(echo "$W" | cut -f8)\" = 1 ]"
grim $OUT/t45-xterm.png
for k in 24 38 30 57 45 2 2 28; do ctl key $k; done; sleep 0.5
check "keyboard reaches the X app" "grep -q 'ola x11' /tmp/xt"
read X Y WW H <<<"$(echo "$W" | cut -f3-6)"
ctl cursor $((X+100)) $((Y+16)); ctl press 0; ctl release 0; ctl press 0; ctl release 0; sleep 0.6
W2=$(win XJanela)
check "double click on title maximizes the X window" "[ \"$(echo "$W2" | cut -f9)\" = 1 ] && [ \"$(echo "$W2" | cut -f5)\" -gt $WW ]"
grim $OUT/t45-max.png
foot -T Nativa sh -c 'sleep 30' & wait_win Nativa; sleep 0.3
check "Wayland and X windows live together" "[ -n \"$(win Nativa)\" ] && [ -n \"$(win XJanela)\" ]"
ctl close XJanela; sleep 0.8
check "close goes through to the X app" "! kill -0 $XT 2>/dev/null && [ -z \"$(win XJanela)\" ]"
check "pixman session runs Xwayland with -glamor off" "grep -q -- \"-glamor off\" /tmp/xwcmd"
for p in $(pgrep -x xde); do awk '/^Pss:/{s+=$2}END{print "xde PSS after X app " s}' /proc/$p/smaps_rollup; done
summary

# Alt+F4 on a window that comes through Xwayland closes it (it used to take the whole session down).
source /proj/tests/lib.sh
export XDE_XWAYLAND_NOGL=/proj/data/xwayland/xde-xwayland-nogl
xde_start
for i in $(seq 50); do dump | grep -q "^layer.xde-bar" && break; sleep 0.1; done; sleep 0.4
export DISPLAY=$(tr "\0" "\n" </proc/$(pgrep -x xde-bar)/environ | sed -n 's/^DISPLAY=//p')
foot -T NATIVE sleep 60 & wait_win NATIVE
xterm -T XW -e sleep 60 & wait_win XW; sleep 0.4; ctl focus XW
wtype -M alt -k F4 -m alt; sleep 0.8
check "session alive after Alt+F4" "kill -0 $XDE_PID"
check "the window closed" "[ -z \"$(win XW)\" ]"
check "the other window stays" "[ -n \"$(win NATIVE)\" ]"
ctl focus NATIVE; wtype -M alt -k F4 -m alt; sleep 0.6
check "Alt+F4 still closes native windows" "[ -z \"$(win NATIVE)\" ]"
summary

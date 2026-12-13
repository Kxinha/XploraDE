# 4.2 login screen: xde -g + xde-greeter over greetd IPC (fake greetd). Run as container root.
source /proj/tests/lib.sh
useradd -m -u 1001 -c 'Maria Souza' maria 2>/dev/null
mkdir -p /tmp/sess; printf '[Desktop Entry]\nName=Xplora DE\nExec=xplora-de-session\n' >/tmp/sess/xplora-de.desktop
printf '[Desktop Entry]\nName=Plasma (Wayland)\nExec=/usr/lib/plasma-dbus-run-session-if-needed startplasma-wayland\n' >/tmp/sess/plasma.desktop
printf '[Desktop Entry]\nName=Escondida\nExec=x\nNoDisplay=true\n' >/tmp/sess/hidden.desktop
export XDE_SESSIONS_DIR=/tmp/sess XDE_GREETER_STATE=/tmp/gstate XDE_POWER_CMD='echo $1 >> /tmp/power'
export GREETD_SOCK=/tmp/greetd.sock XDE_GREETER=/proj/build/xde-greeter PASSWORDS='tester:senha123,maria:abc'
rm -f /tmp/greetd.log /tmp/power /tmp/gstate
python3 /proj/tests/fakegreetd.py $GREETD_SOCK /tmp/greetd.log & FG=$!
start_g(){ rm -f $XDG_RUNTIME_DIR/wayland-0*; /proj/build/xde -g >$OUT/xdeg.log 2>&1 & XDE_PID=$!
  for i in $(seq 50); do [ -S $XDG_RUNTIME_DIR/wayland-0 ] && break; sleep 0.1; done; export WAYLAND_DISPLAY=wayland-0
  for i in $(seq 50); do [ "$(lk)" = "1 1" ] && break; sleep 0.1; done; sleep 0.5; }
lk(){ dump | awk -F'\t' '$1=="lock"{print $2" "$3}'; }
start_g
check "starts locked with the greeter, no bar" "[ \"$(lk)\" = '1 1' ] && pgrep -x xde-greeter >/dev/null && ! pgrep -x xde-bar >/dev/null"
grim $OUT/t42-clock.png
ctl cursor 640 300; ctl press 0; ctl release 0; sleep 0.3
grim $OUT/t42-signin.png
wtype 'errada'; wtype -k Return; sleep 1
check "wrong password: greetd asked, session cancelled, still locked" "grep -q auth_error /dev/null || (grep -q cancel_session /tmp/greetd.log && [ \"$(lk)\" = '1 1' ])"
grim $OUT/t42-wrong.png
check "first user is tester (uid order)" "grep -q 'user tester' /tmp/greetd.log"
wtype -k Down; sleep 0.3; grim $OUT/t42-maria.png
wtype -k F2; sleep 0.3
check "greeter killed: stays locked and comes back" "pkill -9 -x xde-greeter; sleep 1.5; [ \"$(lk)\" = '1 1' ] && pgrep -x xde-greeter >/dev/null"
# the restarted greeter forgot the picks: pick again by clicking (user list bottom left, session pill)
ctl cursor 640 300; ctl press 0; ctl release 0; sleep 0.3
ctl cursor 100 $((720-24-28)); ctl press 0; ctl release 0; sleep 0.3
ctl cursor $((1280-24-96-16-100)) $((720-44)); ctl press 0; ctl release 0; sleep 0.3
grim $OUT/t42-picked.png
ctl cursor $((1280-24-20)) $((720-44)); ctl press 0; ctl release 0; sleep 0.5
check "power button runs poweroff" "grep -qx poweroff /tmp/power"
wtype 'abc'; wtype -k Return
for i in $(seq 40); do kill -0 $XDE_PID 2>/dev/null || break; sleep 0.1; done
check "right password: session started and compositor exits" "! kill -0 $XDE_PID 2>/dev/null && grep -q 'user maria' /tmp/greetd.log && grep -q '^cmd' /tmp/greetd.log"
check "chosen session sent as argv (Plasma)" "grep -q 'cmd \[\"/usr/lib/plasma-dbus-run-session-if-needed\", \"startplasma-wayland\"\]' /tmp/greetd.log"
check "hidden session not offered, password never logged" "! grep -q '\"x\"' /tmp/greetd.log && ! grep -q abc /tmp/greetd.log"
check "last user and session remembered" "[ \"$(cat /tmp/gstate)\" = \"$(printf 'maria\nplasma.desktop')\" ]"
start_g
ctl cursor 640 300; ctl press 0; ctl release 0; sleep 0.3
grim $OUT/t42-remembered.png
wtype 'abc'; wtype -k Return
for i in $(seq 40); do kill -0 $XDE_PID 2>/dev/null || break; sleep 0.1; done
check "next boot starts on the remembered user" "! kill -0 $XDE_PID 2>/dev/null && [ \$(grep -c 'user maria' /tmp/greetd.log) -ge 2 ]"
kill $FG
summary

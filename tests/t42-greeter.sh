# 4.2 login screen: xde -g + xde-greeter over greetd IPC (fake greetd). Run as container root.
source /proj/tests/lib.sh
useradd -m -u 1001 -c 'Maria Souza' maria 2>/dev/null
mkdir -p /tmp/sess; printf '[Desktop Entry]\nName=Xplora DE\nExec=xplora-de-session\n' >/tmp/sess/xplora-de.desktop
printf '[Desktop Entry]\nName=Plasma (Wayland)\nExec=/usr/lib/plasma-dbus-run-session-if-needed startplasma-wayland\n' >/tmp/sess/plasma.desktop
printf '[Desktop Entry]\nName=Escondida\nExec=x\nNoDisplay=true\n' >/tmp/sess/hidden.desktop
export XDE_SESSIONS_DIR=/tmp/sess XDE_GREETER_STATE=/tmp/gstate XDE_POWER_CMD='echo $1 >> /tmp/power'
export GREETD_SOCK=/tmp/greetd.sock XDE_GREETER=/proj/build/xde-greeter PASSWORDS='tester:senha123,maria:abc'
rm -f /tmp/greetd.log /tmp/power /tmp/gstate
# public pictures: maria's face, tester's lock picture, and a face for tester planted by maria (ignored)
export XDE_USERS_DIR=/tmp/pub; rm -rf $XDE_USERS_DIR; mkdir -m 1777 $XDE_USERS_DIR
python3 - <<'PY'
import zlib, struct
def png(path, rgb, w=64, h=64):
    raw = b''.join(b'\0' + bytes(rgb) * w for _ in range(h))
    ch = lambda t, d: struct.pack('>I', len(d)) + t + d + struct.pack('>I', zlib.crc32(t + d))
    open(path, 'wb').write(b'\x89PNG\r\n\x1a\n' + ch(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 2, 0, 0, 0))
        + ch(b'IDAT', zlib.compress(raw)) + ch(b'IEND', b''))
png('/tmp/pub/maria.face', (200, 0, 0)); png('/tmp/pub/tester.face', (0, 200, 0)); png('/tmp/pub/tester.lock', (0, 0, 200))
PY
# themes published by Settings: maria white; tester has one planted by maria (ignored)
echo "theme = white" >/tmp/pub/maria.theme; echo "theme = white" >/tmp/pub/tester.theme; chown maria /tmp/pub/*.theme
chown maria /tmp/pub/maria.face /tmp/pub/tester.face; chown tester /tmp/pub/tester.lock
PX="python3 /proj/tests/tools/px.py"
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
check "tester's lock picture behind the sign in card" "[ \"\$($PX $OUT/t42-signin.png 20 20)\" = '0 0 125' ]"
check "a face planted by another user is ignored" "[ \"\$($PX $OUT/t42-signin.png 640 280)\" != '0 200 0' ]"
wtype 'errada'; wtype -k Return; sleep 1
check "wrong password: greetd asked, session cancelled, still locked" "grep -q auth_error /dev/null || (grep -q cancel_session /tmp/greetd.log && [ \"$(lk)\" = '1 1' ])"
grim $OUT/t42-wrong.png
check "first user is tester (uid order)" "grep -q 'user tester' /tmp/greetd.log"
check "a theme planted by another user is ignored (dark card)" "[ \"\$($PX $OUT/t42-wrong.png 480 210)\" = '32 35 38' ]"
wtype -k Down; sleep 0.3; grim $OUT/t42-maria.png
check "maria gets the theme she uses (white card)" "[ \"\$($PX $OUT/t42-maria.png 480 210)\" = '239 240 241' ]"
check "maria's photo on her sign in card and in the user list" "[ \"\$($PX $OUT/t42-maria.png 640 280)\" = '200 0 0' ] && [ \"\$($PX $OUT/t42-maria.png 698 544)\" = '200 0 0' ]"
wtype -k F2; sleep 0.3
check "greeter killed: stays locked and comes back" "pkill -9 -x xde-greeter; sleep 1.5; [ \"$(lk)\" = '1 1' ] && pgrep -x xde-greeter >/dev/null"
# the restarted greeter forgot the picks: pick again by clicking (users under the card, session bottom left)
ctl cursor 640 300; ctl press 0; ctl release 0; sleep 0.3
ctl cursor 698 544; ctl press 0; ctl release 0; sleep 0.3
ctl cursor 144 678; ctl press 0; ctl release 0; sleep 0.3
grim $OUT/t42-picked.png
ctl cursor 1194 678; ctl press 0; ctl release 0; sleep 0.5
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

# 2.6 portal backend: Screenshot + ScreenCast through the real xdg-desktop-portal frontend.
source /proj/tests/lib.sh
export XDG_RUNTIME_DIR HOME=/tmp/home; mkdir -p $HOME
eval $(dbus-daemon --session --fork --print-address=1 | sed 's/^/export DBUS_SESSION_BUS_ADDRESS=/')
pipewire >/tmp/pw.log 2>&1 & sleep 0.5; wireplumber >/tmp/wp.log 2>&1 & sleep 1
export XDG_CURRENT_DESKTOP=XploraDE XDG_DESKTOP_PORTAL_DIR=/proj/data/portal
mkdir -p $XDG_CONFIG_HOME/xdg-desktop-portal && cp /proj/data/portal/xplorade-portals.conf $XDG_CONFIG_HOME/xdg-desktop-portal/
export XDE_HEADLESS_OUTPUTS=${OUTS:-1}
xde_start
for i in $(seq 50); do dump | grep -q "^layer.xde-bar" && break; sleep 0.1; done
foot -T Terminal >/dev/null 2>&1 & wait_win Terminal; sleep 0.5
/proj/build/xde-portal >/tmp/xp.log 2>&1 & XP=$!
/usr/lib/xdg-desktop-portal -r -v >/tmp/fe.log 2>&1 & FE=$!
sleep 1.5
OUT=$OUT python3 /proj/tests/portalclient.py shot >/tmp/shot.out 2>&1 &
for i in $(seq 40); do dump | grep -q $'^layer\txde-screenpick' && break; sleep 0.1; done; sleep 0.4
check "first non-interactive screenshot asks permission (dialog)" "dump | grep -q $'^layer\txde-screenpick' && grep -q asking /tmp/xp.log"
grim $OUT/t26-ask.png
# Allow: card 440x172 centered, 104 px buttons at the right, 48 px from the bottom
click(){ ctl cursor $1 $2; ctl press 0; ctl release 0; sleep 0.3; }
click $((640+220-16-104-8-52)) $((360-86+172-48+16))
for i in $(seq 40); do grep -q "^shot" /tmp/shot.out && break; sleep 0.1; done
R=$(cat /tmp/shot.out); echo "$R"
check "access granted, dialog gone" "grep -q 'access granted' /tmp/xp.log && ! dump | grep -q xde-screenpick"
F=$(echo "$R" | sed -n 's|^shot 0 file://||p' | python3 -c 'import sys,urllib.parse;print(urllib.parse.unquote(sys.stdin.read().strip()))')
check "Screenshot returns a file uri" "[ -n \"$F\" ] && [ -f \"$F\" ]"
check "saved in Pictures/Screenshots as a 1280x720 png" "echo \"$F\" | grep -q '/Pictures/Screenshots/Screenshot' && file \"$F\" | grep -q '1280 x 720'"
cp "$F" $OUT/t26-shot.png 2>/dev/null
R=$(OUT=$OUT python3 /proj/tests/portalclient.py shot 2>&1)
check "second screenshot needs no dialog (permission stored)" "echo \"$R\" | grep -q '^shot 0 file://' && [ $(grep -c asking /tmp/xp.log) = 1 ]"
(for i in $(seq 40); do ctl cursor $((100+i*10)) 300; sleep 0.1; done) & 
R=$(OUT=$OUT timeout 60 python3 /proj/tests/portalclient.py cast 3 2 2>&1 & sleep 3; pgrep -x xde-portal >/dev/null && ls /proc/$XP/task | wc -l > /tmp/thr; wait); echo "$R"
check "ScreenCast session + start gave a PipeWire node" "echo \"$R\" | grep -q '^stream [0-9]* 1280x720'"
check "frames received through the portal fd" "echo \"$R\" | grep -q '^gst 0' && [ -f $OUT/t26-frame0.png ] && file $OUT/t26-frame2.png | grep -q '1280 x 720'"
check "session closed cleanly" "echo \"$R\" | grep -q closed && grep -q 'closed' /tmp/xp.log"
check "portal single thread while streaming ($(cat /tmp/thr 2>/dev/null))" "[ \"$(cat /tmp/thr)\" = 1 ]"
T0=$(awk '{print $14+$15}' /proc/$XP/stat); sleep 3; T1=$(awk '{print $14+$15}' /proc/$XP/stat)
check "portal idle 0 ticks with nothing to do" "[ $T0 = $T1 ]"
cat /tmp/xp.log; grep -i -E "screenshot|access|warn" /tmp/fe.log | head
summary

# 2.6 with two screens: the Win11 style picker, cancel, and idle exit.
OUTS=2
source /proj/tests/lib.sh
export HOME=/tmp/home; mkdir -p $HOME
eval $(dbus-daemon --session --fork --print-address=1 | sed 's/^/export DBUS_SESSION_BUS_ADDRESS=/')
pipewire >/tmp/pw.log 2>&1 & sleep 0.5; wireplumber >/tmp/wp.log 2>&1 & sleep 1
export XDG_CURRENT_DESKTOP=XploraDE XDG_DESKTOP_PORTAL_DIR=/proj/data/portal XDE_HEADLESS_OUTPUTS=2
mkdir -p $XDG_CONFIG_HOME/xdg-desktop-portal && cp /proj/data/portal/xplorade-portals.conf $XDG_CONFIG_HOME/xdg-desktop-portal/
xde_start
for i in $(seq 50); do dump | grep -q "^layer.xde-bar" && break; sleep 0.1; done
dump | grep ^output
/proj/build/xde-portal >/tmp/xp.log 2>&1 & XP=$!
/usr/lib/xdg-desktop-portal -r >/tmp/fe.log 2>&1 &
sleep 1.5
click(){ ctl cursor $1 $2; ctl press 0; ctl release 0; sleep 0.3; }
OUT=$OUT python3 -u /proj/tests/portalclient.py cast 1 >/tmp/c1.out 2>&1 &
for i in $(seq 40); do [ $(dump | grep -c $'^layer\txde-screenpick') = 2 ] && break; sleep 0.1; done; sleep 0.3
check "two screens: a picker overlay on each" "[ $(dump | grep -c $'^layer\txde-screenpick') = 2 ]"
ctl cursor 1900 300; sleep 0.3
grim $OUT/t26-pick.png
click 1900 300
for i in $(seq 80); do grep -q '^gst' /tmp/c1.out && break; sleep 0.1; done
cat /tmp/c1.out
check "clicking the second screen streams it" "grep -q 'streams HEADLESS-2' /tmp/xp.log && grep -q '^gst 0' /tmp/c1.out && ! dump | grep -q xde-screenpick"
OUT=$OUT python3 -u /proj/tests/portalclient.py cast 1 >/tmp/c2.out 2>&1 &
for i in $(seq 40); do dump | grep -q xde-screenpick && break; sleep 0.1; done; sleep 0.3
wtype -k Escape; sleep 1
cat /tmp/c2.out
check "Esc cancels: app gets 'cancelled' (1), picker gone" "grep -q '^start 1' /tmp/c2.out && ! dump | grep -q xde-screenpick"
for th in win11-dark dark; do echo "theme = $th" > $XDG_CONFIG_HOME/xplora-de/xde.conf; done
sleep 0.3
check "portal still alive while recently used" "kill -0 $XP"
for i in $(seq 40); do kill -0 $XP 2>/dev/null || break; sleep 1; done
check "portal exits by itself when idle (on demand, 0 KB idle)" "! kill -0 $XP 2>/dev/null && grep -q 'idle, exiting' /tmp/xp.log"
summary

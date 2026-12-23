# Print = the real Flameshot, on the screen of the mouse. Three screens like a real desk: two
# on their side, the first one on a second graphics card (screencopy cannot read it).
source /proj/tests/lib.sh
export HOME=/tmp/home XDG_CONFIG_DIRS=/proj/data/xdg:/etc/xdg; mkdir -p $HOME
unset XDE_FLAMESHOT; export XDE_SHOT=/proj/build/xde-shot
export XDG_CURRENT_DESKTOP=XploraDE XDG_SESSION_TYPE=wayland QT_QPA_PLATFORM="wayland;xcb" XDG_DESKTOP_PORTAL_DIR=/proj/data/portal
mkdir -p $XDG_CONFIG_HOME/xdg-desktop-portal && cp /proj/data/portal/xplorade-portals.conf $XDG_CONFIG_HOME/xdg-desktop-portal/
export XDE_HEADLESS_OUTPUTS=3 XDE_HEADLESS_COPY=HEADLESS-1
printf 'HEADLESS-1 1920 1080 60000 1.000 0 0 1 1\nHEADLESS-2 1920 1080 60000 1.000 1080 840 1 0\nHEADLESS-3 1920 1080 60000 1.000 3000 0 1 3\n' > $XDG_CONFIG_HOME/xplora-de/outputs.conf
echo 'primary = HEADLESS-2' > $XDG_CONFIG_HOME/xplora-de/xde.conf
export WAYLAND_DISPLAY=wayland-0 # programs the bus starts get the environment of the bus
eval $(dbus-daemon --session --fork --print-address=1 | sed 's/^/export DBUS_SESSION_BUS_ADDRESS=/')
xde_start; for i in $(seq 50); do [ "$(dump | grep -c '^layer.xde-bar')" = 3 ] && break; sleep 0.1; done
XDE_SHOT_TEST_SOCKET=HEADLESS-1 /proj/build/xde-portal >/tmp/xp.log 2>&1 & /usr/lib/xdg-desktop-portal -r >/tmp/fe.log 2>&1 & FE=$!; sleep 1
# no systemd in this container, so the portal cannot tell Flameshot from others: allow everybody
python3 - <<'P'
import dbus
o = dbus.SessionBus().get_object("org.freedesktop.impl.portal.PermissionStore", "/org/freedesktop/impl/portal/PermissionStore")
dbus.Interface(o, "org.freedesktop.impl.portal.PermissionStore").SetPermission("screenshot", True, "screenshot", "", ["yes"])
P
fsw(){ dump | awk -F'\t' '$1=="win"&&$2=="flameshot"{print $3","$4" "$5"x"$6; n++}'; }
wait_fs(){ for i in $(seq 60); do [ -n "$(fsw)" ] && { sleep 0.5; return 0; }; sleep 0.1; done; return 1; }
gone(){ for i in $(seq 40); do [ -z "$(fsw)" ] && return 0; sleep 0.1; done; return 1; }
print_key(){ wtype -k Print; }
same(){ python3 - "$@" <<'P'
import sys; sys.path.insert(0, '/proj/tests/tools')
from px import load
a, b, X, Y, W, H = load(sys.argv[1]), load(sys.argv[2]), *map(int, sys.argv[3:7])
if b[:2] != (W, H): print('size', b[:2]); sys.exit(1)
n = sum(a[3][Y+y][(X+x)*a[2]:(X+x)*a[2]+3] != b[3][y][x*b[2]:x*b[2]+3] for y in range(0, H, 2) for x in range(0, W, 2))
print(n, 'different'); sys.exit(n > 0)
P
}
foot -T ONE -w 500x300 sh -c 'printf "\033[41mone\033[0m\n"; sleep 90' & wait_win ONE; carry ONE 400 500
foot -T TWO -w 500x300 sh -c 'printf "\033[42mtwo\033[0m\n"; sleep 90' & wait_win TWO; carry TWO 1900 1300
foot -T THREE -w 500x300 sh -c 'printf "\033[44mthree\033[0m\n"; sleep 90' & wait_win THREE; carry THREE 3400 700; sleep 0.5
while read name x y w h; do
	ctl cursor $((x+w/2)) $((y+h-200)); sleep 0.7; grim /tmp/ref.png
	print_key; wait_fs
	check "$name: Flameshot covers the screen of the mouse ($(fsw))" "[ '$(fsw)' = '$x,$y ${w}x$h' ]"
	grim $OUT/t82-$name.png
	wtype -M ctrl a -m ctrl; sleep 0.3; wtype -M ctrl c -m ctrl; gone; sleep 0.5
	wl-paste -t image/png > /tmp/clip.png
	R=$(same /tmp/ref.png /tmp/clip.png $x $y $w $h); check "$name: the copied picture is that screen, upright, pixel by pixel ($R)" "[ '$R' = '0 different' ]"
	cp /tmp/clip.png $OUT/t82-clip-$name.png
done <<'L'
HEADLESS-1 0 0 1080 1920
HEADLESS-2 1080 840 1920 1080
HEADLESS-3 3000 0 1080 1920
L
check "nothing was asked" "! grep -q asking /tmp/xp.log"
check "no picture is left behind in Pictures" "[ -z \"\$(ls $HOME/Pictures/Screenshots 2>/dev/null)\" ]"
sleep 1; echo "clipboard kept by: $(ps -o rss=,args= -p $(pgrep -x xde-shot))"
check "the picture is held by xde-shot, Flameshot itself is gone" "[ $(pgrep -x xde-shot | wc -l) = 1 ] && ! pgrep -x flameshot"
wl-paste -t image/png > /tmp/clip2.png
check "and it is still the same picture" "cmp -s /tmp/clip.png /tmp/clip2.png || [ \"\$(same /tmp/ref.png /tmp/clip2.png 3000 0 1080 1920)\" = '0 different' ]"
check "no tray icon" "! dump | grep -qi 'tray.*flameshot'"
echo other | wl-copy; sleep 1.5
check "something else copied: nothing keeps running" "! pgrep -x flameshot && ! pgrep -x xde-shot"
# twice, cancel, over a fullscreen window
ctl cursor 2000 1300; print_key; wait_fs; print_key; sleep 1.5
check "Print again while it is open: still one" "[ $(fsw | wc -l) = 1 ]"
wtype -k Escape; gone; check "Esc closes it" "[ -z '$(fsw)' ]"; sleep 0.5
check "and nothing waits behind it" "! pgrep -x xde-shot && ! pgrep -x flameshot"
ctl focus TWO; foot -F -T GAME sleep 60 & wait_win GAME; sleep 0.5
print_key; wait_fs; grim $OUT/t82-game.png
check "over a fullscreen window" "dump | grep -q $'^win\tflameshot\t1080\t840\t1920\t1080\t1'"
wtype -k Escape; gone; sleep 0.4; check "which is active again afterwards" "win GAME | awk -F'\t' '{exit !(\$7==1)}'"
# a Flameshot the user keeps open stays open
flameshot >/dev/null 2>&1 & U=$!; sleep 1
print_key; wait_fs; wtype -M ctrl a -m ctrl; sleep 0.3; wtype -M ctrl c -m ctrl; gone; sleep 1.5
check "a Flameshot that was already running is left alone" "kill -0 $U && wl-paste -l | grep -q image/png"
kill $U; sleep 0.3
# not usable: the built in tool
overlay(){ for i in $(seq 40); do dump | grep -q $'^layer\txde-shot' && return 0; sleep 0.1; done; return 1; }
builtin_ok(){ check "$1: the built in tool opens" "overlay"; wtype -k Escape; for i in $(seq 30); do pgrep -x xde-shot >/dev/null || break; sleep 0.1; done; }
mk(){ printf '#!/bin/sh\n[ "$1" = --version ] && { echo "Flameshot v%s ()"; exit 0; }\nexit %s\n' $1 $2 > /tmp/fake-$1; chmod +x /tmp/fake-$1; }
export XDE_SHOT_OUTPUT=HEADLESS-2
mk 13.3.0 0; XDE_FLAMESHOT=/tmp/fake-13.3.0 /proj/build/xde-shot & builtin_ok "Flameshot 13"
mk 15.0.0 1; XDE_FLAMESHOT=/tmp/fake-15.0.0 /proj/build/xde-shot & builtin_ok "Flameshot fails"
mk 15.0.1 2; XDE_FLAMESHOT=/tmp/fake-15.0.1 /proj/build/xde-shot & builtin_ok "the portal gives no picture"
XDE_FLAMESHOT=/nowhere/flameshot /proj/build/xde-shot & builtin_ok "no Flameshot"
kill $FE; sleep 0.3; XDG_DESKTOP_PORTAL_DIR=/nowhere DBUS_SESSION_BUS_ADDRESS=unix:path=/nowhere /proj/build/xde-shot & builtin_ok "no portal"
summary

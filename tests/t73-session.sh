# 5.9 session duties of the shell: programs at login, lock before suspend, loginctl
# lock-session, "keep the screen on" over D-Bus, media keys, taskbar desktops.
source /proj/tests/lib.sh
eval $(dbus-daemon --session --fork --print-address=1 | sed 's/^/export DBUS_SESSION_BUS_ADDRESS=/')
export DBUS_SYSTEM_BUS_ADDRESS=$(dbus-daemon --session --fork --print-address=1)
rm -f /tmp/fs.log /tmp/au-*
python3 /proj/tests/fakesession.py 2>/tmp/fs.err &
for i in $(seq 50); do grep -q ready /tmp/fs.log 2>/dev/null && break; sleep 0.1; done
fs(){ echo "$*" > /tmp/fs.ctl; sleep 0.3; }
logged(){ for i in $(seq 25); do grep -q "$1" /tmp/fs.log && return 0; sleep 0.1; done; return 1; }
# startup entries: normal, terminal, off here, hidden, other desktop, disabled, missing program, overridden system one
A=$XDG_CONFIG_HOME/autostart; mkdir -p $A /tmp/sysconf/autostart; export XDG_CONFIG_DIRS=/tmp/sysconf
entry(){ printf '[Desktop Entry]\nType=Application\nName=%s\nExec=touch /tmp/au-%s\n%s\n' $2 $2 "$3" > $1/$2.desktop; }
entry $A plain; entry $A off; entry $A hidden Hidden=true; entry $A kde "OnlyShowIn=KDE;"; entry $A notus "NotShowIn=XploraDE;"
entry $A disabled X-GNOME-Autostart-enabled=false; entry $A noexe TryExec=/nope; entry $A late X-GNOME-Autostart-Delay=1
entry /tmp/sysconf/autostart system; entry /tmp/sysconf/autostart over; entry $A over Hidden=true; entry $A field; sed -i 's/au-field/au-field %U/' $A/field.desktop
echo off.desktop > $XDG_CONFIG_HOME/xplora-de/autostart.off
export XDG_SESSION_ID=7 XDE_LOGIN=1 XDG_CURRENT_DESKTOP=XploraDE
export XDE_LOCKER="/proj/build/xde-lock"
echo "workspaces = 3" >> $XDG_CONFIG_HOME/xplora-de/xde.conf
xde_start
for i in $(seq 50); do dump | grep -q "^layer.xde-bar" && break; sleep 0.1; done
sleep 1.6
check "startup programs ran, and only the right ones ($(cd /tmp; echo au-*))" "[ \"$(cd /tmp; echo au-*)\" = 'au-field au-late au-plain au-system' ]"
rm -f /tmp/au-*; pkill -9 -x xde-bar; sleep 1
for i in $(seq 50); do dump | grep -q "^layer.xde-bar" && break; sleep 0.1; done; sleep 0.5
check "a shell that comes back after a crash does not start them again" "! ls /tmp/au-* >/dev/null 2>&1"
geom(){ echo "geom /tmp/geom" > $XDG_RUNTIME_DIR/xde-bar.ctl; sleep 0.25; cat /tmp/geom; }
# suspend
check "holds suspend until the screen is locked" "logged 'inhibit sleep delay'"
: > /tmp/fs.log; fs sleep 1
check "locked before the computer sleeps" "dump | grep -q '^locked.1' || dump | grep -qi '^lock.*1'"
dump | grep -i lock | head -3
check "then lets it sleep" "logged 'released sleep'"
fs sleep 0
check "ready for the next suspend after waking" "logged 'inhibit sleep'"
pkill -x xde-lock; sleep 0.2; echo; kill $XDE_PID; sleep 0.5
echo "lock_on_sleep = 0" >> $XDG_CONFIG_HOME/xplora-de/xde.conf; : > /tmp/fs.log; xde_start; sleep 1; fs sleep 1
check "lock_on_sleep = 0: sleeps without locking" "logged 'released sleep' && ! pgrep -x -r R,S,D xde-lock"
fs lock; sleep 0.4
check "loginctl lock-session locks" "pgrep -x -r R,S,D xde-lock"
kill $XDE_PID; sleep 0.5; pkill -9 -x xde-lock; : > /tmp/fs.log; xde_start; sleep 1
# keep awake
inhib(){ dump | awk -F'\t' '$1=="idle"' ; }
AW(){ geom | awk -F'\t' '$1=="session"{print $3}'; }
cat > /tmp/inh.py <<'PY'
import dbus, sys, time
b = dbus.SessionBus()
o = b.get_object('org.freedesktop.ScreenSaver', sys.argv[1])
c = o.Inhibit('player', 'video', dbus_interface='org.freedesktop.ScreenSaver'); print(int(c), flush=True)
sys.stdin.readline()
if len(sys.argv) > 2: o.UnInhibit(c, dbus_interface='org.freedesktop.ScreenSaver')
if len(sys.argv) > 2: sys.stdin.readline()
PY
mkfifo /tmp/k1 /tmp/k2 2>/dev/null
python3 /tmp/inh.py /org/freedesktop/ScreenSaver x < /tmp/k1 & exec 8>/tmp/k1; sleep 0.6
python3 /tmp/inh.py /ScreenSaver < /tmp/k2 & P2=$!; exec 9>/tmp/k2; sleep 0.6
check "two apps keep the screen on ($(AW))" "[ $(AW) = awake=2 ]"
echo >&8; sleep 0.4; check "UnInhibit" "[ $(AW) = awake=1 ]"
kill -9 $P2; sleep 0.4; check "an app that dies stops counting" "[ $(AW) = awake=0 ]"
echo >&8
# media keys
: > /tmp/fs.log
wtype -k XF86AudioPlay; sleep 0.6; wtype -k XF86AudioNext; sleep 0.6; wtype -k XF86AudioPrev; sleep 0.6; wtype -k XF86AudioPlay; sleep 0.6
cat /tmp/fs.log
check "media keys go to the player that is playing, and stay on it once paused" "[ \"$(tr '\n' ' ' </tmp/fs.log)\" = 'music PlayPause music Next music Previous music PlayPause ' ]"
# desktops on the taskbar
g(){ geom | awk -F'\t' -v m=$1 '$1=="module"&&$2==m{print $3,$4}'; }
read CX CW <<<"$(g desktops)"
check "taskbar shows 3 desktops (${CW} px)" "[ $CW = 78 ]"
foot -T ONE sleep 60 & wait_win ONE; sleep 0.3
nent(){ geom | awk -F'\t' '$1=="taskbar"{print $6}'; }
check "a window here has its button" "[ $(nent) = 1 ]"
ctl cursor $((CX+20)) 696; ctl press 0; ctl release 0; sleep 0.4
check "click goes to desktop 3" "dump | grep -q $'^ws\t3\t3' || dump | grep -q '^ws.3'"
check "and its taskbar is empty" "[ $(nent) = 0 ]"
grim $OUT/t73-desks.png
ctl scroll -15; sleep 0.4; ctl scroll -15; sleep 0.4
check "wheel over them steps back to 1" "dump | grep -q $'^ws\t1' || dump | grep -q '^ws.1'"
check "with its window" "[ $(nent) = 1 ]"
echo "workspaces = 1" >> $XDG_CONFIG_HOME/xplora-de/xde.conf; sleep 0.5; read _ CW <<<"$(g desktops)"
check "a single desktop hides them" "[ $CW = 0 ]"
summary

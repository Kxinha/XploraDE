# 5.9 administrator password window: the shell is the session's polkit agent.
source /proj/tests/lib.sh
eval $(dbus-daemon --session --fork --print-address=1 | sed 's/^/export DBUS_SESSION_BUS_ADDRESS=/')
export DBUS_SYSTEM_BUS_ADDRESS=$(dbus-daemon --session --fork --print-address=1)
rm -f /tmp/fs.log /tmp/helper.log
python3 /proj/tests/fakesession.py 2>/tmp/fs.err &
for i in $(seq 50); do grep -q ready /tmp/fs.log 2>/dev/null && break; sleep 0.1; done
fs(){ echo "$*" > /tmp/fs.ctl; sleep 0.5; }
logged(){ for i in $(seq 25); do grep -q "$1" /tmp/fs.log && return 0; sleep 0.1; done; return 1; }
export XDG_SESSION_ID=7 XDE_AUTH=/proj/build/xde-auth XDE_POLKIT_HELPER=/proj/tests/fakehelper.sh
xde_start
for i in $(seq 50); do dump | grep -q "^layer.xde-bar" && break; sleep 0.1; done
lay(){ dump | awk -F'\t' '$1=="layer"&&$2=="xde-auth"{print $4,$5,$6,$7}'; }
check "registered for the session" "logged 'agent unix-session 7'"
foot -T TERM sh -c 'cat > /tmp/typed' & wait_win TERM; sleep 0.3
ME=$(id -u)
fs auth 0 $ME
read X Y W H <<<"$(lay)"; echo "window $X $Y $W $H"
check "asks in a window" "[ -n '$W' ]"
grim $OUT/t74-ask.png
wtype "errada"; sleep 0.2; grim $OUT/t74-typed.png
check "the user itself comes first among the administrators" "grep -q '^$(id -un) cookie-123' /tmp/helper.log"
# clicking the window behind must not take the keyboard away
ctl cursor $((X+W+60)) $((Y+20)); ctl press 0; ctl release 0; ctl focus TERM; wtype "1"; sleep 0.2
wtype -k Return; sleep 0.9
grim $OUT/t74-wrong.png
check "wrong password: still asking, nothing granted" "[ -n \"\$(lay)\" ] && ! grep -q 'auth ok' /tmp/fs.log && [ $(wc -l </tmp/helper.log) = 2 ]"
wtype "certa ção"; sleep 0.2; wtype -k Return; sleep 0.8
check "right password: granted and the window is gone" "logged 'auth ok' && [ -z \"\$(lay)\" ]"
wtype "ok" -k Return; sleep 0.3
check "the keyboard goes back to the window behind, which never saw the password" "[ \"\$(cat /tmp/typed)\" = ok ]"
: > /tmp/fs.log; fs auth $ME; wtype -k Escape
check "Esc refuses" "logged 'auth error org.freedesktop.PolicyKit1.Error.Cancelled'"
: > /tmp/fs.log; fs auth $ME; fs cancel
check "polkit withdraws the question: window closes" "logged 'auth error' && [ -z \"\$(lay)\" ]"
: > /tmp/fs.log; : > /tmp/helper.log; fs auth $ME; fs auth $ME
check "two at once wait in line" "[ $(dump | grep -c '^layer.xde-auth') = 1 ]"
wtype -k Escape; sleep 0.7; check "the second opens next" "[ -n \"\$(lay)\" ] && [ $(grep -c 'auth error' /tmp/fs.log) = 1 ]"
wtype -k Escape; sleep 0.5; check "and ends" "[ -z \"\$(lay)\" ] && [ \$(grep -c 'auth error' /tmp/fs.log) = 2 ]"
: > /tmp/fs.log; fs spoof
check "only polkitd may ask for a password" "logged 'spoof refused' && [ -z \"\$(lay)\" ]"
: > /tmp/fs.log; fs restart; check "registers again when polkitd restarts" "logged 'agent unix-session 7'"
# user picker, and a helper that is not there
: > /tmp/helper.log; fs auth 0 $ME; wtype -k Down; sleep 0.4; grim $OUT/t74-root.png
check "arrow picks the other administrator" "tail -1 /tmp/helper.log | grep -q '^root '"
wtype -k Escape; sleep 0.4
check "password never in a command line or log" "! grep -rq 'certa' /tmp/fs.log /tmp/helper.log $OUT/xde.log"
summary

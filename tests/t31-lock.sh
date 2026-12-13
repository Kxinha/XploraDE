# 3.1 lock screen: ext-session-lock-v1 + PAM, and the session stays locked if the locker or shell dies.
source /proj/tests/lib.sh
export XDE_LOCKER=/proj/build/xde-lock
xde_start
for i in $(seq 50); do dump | grep -q "^layer.xde-bar" && break; sleep 0.1; done
lk(){ dump | awk -F'\t' '$1=="lock"{print $2" "$3}'; }
rm -f /tmp/typed
foot -T Segredo sh -c 'cat > /tmp/typed' & wait_win Segredo; sleep 0.4
wtype 'antes'; sleep 0.2
check "unlocked at start" "[ \"$(lk)\" = '0 0' ]"
wtype -M logo -k l -m logo
for i in $(seq 50); do [ "$(lk)" = "1 1" ] && break; sleep 0.1; done; sleep 0.5
check "Win+L locks the session" "[ \"$(lk)\" = '1 1' ] && pgrep -x xde-lock >/dev/null"
grim $OUT/t31-clock.png
wtype 'vazou'; sleep 0.3
check "typing while locked never reaches the window" "! grep -q vazou /tmp/typed"
grim $OUT/t31-signin.png
sleep 0.6; grim /tmp/blinkA.png; sleep 0.53; grim /tmp/blinkB.png
check "caret blinks in the password field" "! cmp -s /tmp/blinkA.png /tmp/blinkB.png"
wtype -k Caps_Lock; sleep 0.3; grim $OUT/t31-caps.png; wtype -k Caps_Lock; sleep 0.2
ctl cursor 400 300; ctl press 0; ctl release 0
check "a click does not focus or raise the window" "[ \"$(lk)\" = '1 1' ]"
for i in 1 2 3 4 5; do wtype -k BackSpace; done
wtype 'errada'; wtype -k Return; sleep 3
check "wrong password: still locked" "[ \"$(lk)\" = '1 1' ]"
grim $OUT/t31-wrong.png
sleep 0.05
LP=$(pgrep -x xde-lock)
kill -9 $LP; sleep 0.15
check "locker killed: session STAYS locked" "[ \"$(lk | cut -d' ' -f1)\" = 1 ]"
grim $OUT/t31-crashed.png
wtype 'vazou2'; sleep 0.2
check "and keys still go nowhere" "! grep -q vazou2 /tmp/typed"
for i in $(seq 40); do [ "$(lk)" = "1 1" ] && break; sleep 0.1; done; sleep 0.4
check "a new locker comes up by itself" "[ \"$(lk)\" = '1 1' ] && [ \"$(pgrep -x xde-lock)\" != \"$LP\" ]"
pkill -9 -x xde-bar; sleep 0.3
check "shell (bar) crash: still locked" "[ \"$(lk)\" = '1 1' ]"
/proj/build/xde-lock; RC=$?
check "a second locker is refused while one runs" "[ $RC = 1 ] && [ \"$(lk)\" = '1 1' ]"
wtype -k Escape; sleep 0.2; wtype 'senha123'; wtype -k Return; sleep 2
check "right password unlocks" "[ \"$(lk)\" = '0 0' ] && ! pgrep -x xde-lock >/dev/null"
wtype 'depois'; wtype -k Return; sleep 0.3
check "window gets the keyboard back" "grep -q depois /tmp/typed && ! grep -q vazou /tmp/typed"
grim $OUT/t31-after.png
summary

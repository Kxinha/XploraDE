# Idle: screens off, lock, suspend, wake; video, fullscreen and D-Bus users keep it on. 1 "minute" = 600 ms.
source /proj/tests/lib.sh
export XDE_IDLE_UNIT_MS=600 XDE_SUSPEND_CMD='echo x >>/tmp/suspended' XDE_LOCKER=/proj/build/xde-lock XDE_HEADLESS_OUTPUTS=2
C=$XDG_CONFIG_HOME/xplora-de/xde.conf
printf 'idle_screen_off = 2\nidle_lock = 0\nidle_suspend = 0\n' >> $C
xde_start
off(){ dump | awk -F'\t' '$1=="idle"{print $5}'; }
on_n(){ dump | awk -F'\t' '$1=="power"&&$3==1' | wc -l; }
foot -T A -w 500x300 sleep 90 & wait_win A; ctl cursor 100 100
check "screens on at first" "[ $(off) = 0 ] && [ $(on_n) = 2 ]"
sleep 1.6; check "both screens off after the limit" "[ $(off) = 1 ] && [ $(on_n) = 0 ]"
check "windows and bars stay where they are" "[ -n \"$(win A)\" ] && [ $(dump | grep -c '^layer.xde-bar') = 2 ] && [ $(dump | grep -c '^output') = 2 ]"
ctl move 5 0; check "mouse wakes both" "[ $(off) = 0 ] && [ $(on_n) = 2 ]"
grim /tmp/w.png; check "picture is back" "[ -s /tmp/w.png ]"
sleep 1.6; wtype x; sleep 0.2; check "a key wakes too" "[ $(on_n) = 2 ]"
for i in 1 2 3 4 5; do ctl move 1 0; sleep 0.3; done; check "stays on while in use" "[ $(off) = 0 ]"
ctl focus A
/proj/build/xde-gameclient --title GAME --seconds 3 >/dev/null 2>&1 & wait_win GAME; sleep 2
check "a fullscreen game keeps it on" "[ $(off) = 0 ]"
sleep 1.4; sleep 1.5; check "off again after the game" "[ $(off) = 1 ]"
ctl move 1 0
/proj/build/xde-inputclient inhibit VID >/dev/null & VP=$!; wait_win VID; sleep 2
check "a video (idle-inhibit) keeps it on" "[ $(off) = 0 ]"
ctl ws 2; sleep 1.8; check "not when it is on another desktop" "[ $(off) = 1 ]"
ctl move 1 0; ctl ws 1; sleep 0.2; kill $VP; sleep 1.7; check "off after the video ends" "[ $(off) = 1 ]"
ctl move 1 0
# lock then screens then suspend
printf 'idle_screen_off = 3\nidle_lock = 1\nidle_suspend = 5\n' > /tmp/add; grep -v ^idle_ $C > /tmp/c2; cat /tmp/add >> /tmp/c2; cat /tmp/c2 > $C; sleep 0.3; ctl move 1 0
sleep 1.1; check "locks" "dump | grep -q $'^lock\t1\t1'"
sleep 1.1; check "screens off sooner on the lock screen" "[ $(off) = 1 ]"
sleep 1.8; check "suspend command ran once" "[ \"$(cat /tmp/suspended 2>/dev/null | wc -l)\" = 1 ]"
ctl move 3 0; check "wakes to the lock screen" "[ $(off) = 0 ] && dump | grep -q $'^lock\t1'"
check "xde alive" "kill -0 $XDE_PID"
summary

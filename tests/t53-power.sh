# 5.5 Leave button of the menu: Lock, Sleep, Sign out, Restart, Shut down.
source /proj/tests/lib.sh
export XDE_REBOOT_CMD="touch /tmp/pw-reboot" XDE_POWEROFF_CMD="touch /tmp/pw-off" XDE_LOCK_CMD="touch /tmp/pw-lock" XDE_SUSPEND_CMD="touch /tmp/pw-sleep"
rm -f /tmp/pw-*
xde_start
for i in $(seq 50); do dump | grep -q "^layer.xde-bar" && break; sleep 0.1; done
menu_up(){ dump | grep -q $'^layer\txde-start.*\t1$'; }
start(){ ctl cursor $(tile 0); ctl press 0; ctl release 0; sleep 0.3; }
# Leave at the bottom right corner of the 680x580 menu; its list ends above the footer, 200 wide, rows of 32
pick(){ start; IFS=$'\t' read _ _ _ MX MY _ <<<"$(dump | grep $'^layer\txde-start')"; ctl cursor $((MX+624)) $((MY+555)); ctl press 0; ctl release 0; sleep 0.3; [ "$1" = shot ] && grim $OUT/t53-power.png
	ctl cursor $((MX+570)) $((MY + 580-50-5*32-8 + 4 + $2*32 + 16)); ctl press 0; ctl release 0; sleep 0.5; }
pick shot 3
check "Restart runs the reboot command" "[ -e /tmp/pw-reboot ]"
check "menu closed after a choice" "! menu_up"
pick - 4
check "Shut down runs the poweroff command" "[ -e /tmp/pw-off ]"
pick - 0
check "Lock runs the locker" "[ -e /tmp/pw-lock ]"
pick - 1
check "Sleep runs the suspend command" "[ -e /tmp/pw-sleep ]"
pick - 2
for i in $(seq 30); do kill -0 $XDE_PID 2>/dev/null || break; sleep 0.1; done
check "Sign out ends the session" "! kill -0 $XDE_PID 2>/dev/null"
summary

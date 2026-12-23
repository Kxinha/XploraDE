# The shell (bar, desktop, tray) comes back when it dies, without a tight loop when it cannot start.
source /proj/tests/lib.sh
xde_start
alive(){ pgrep -x -r R,S,D xde-bar >/dev/null; } # not the zombies nobody reaps in a container
up(){ dump | grep -q $'^layer\txde-bar\t.*\t1$'; }
wait_up(){ for i in $(seq 60); do up && return 0; sleep 0.1; done; return 1; }
check "bar up" wait_up
foot -T KEEP sleep 90 & wait_win KEEP
B0=$(pgrep -x xde-bar); kill -9 $B0; sleep 0.2
check "bar is back after a crash" "wait_up"
B1=$(pgrep -x xde-bar); check "a new process ($B0 $B1), only one" "[ -n '$B1' ] && [ '$B1' != '$B0' ] && [ $(pgrep -cx xde-bar) = 1 ]"
check "open windows survive" "[ -n \"$(win KEEP)\" ]"
check "no zombie left" "! ps -eo stat,comm 2>/dev/null | grep -q '^Z.*xde-bar'"
kill -TERM $B1; for i in $(seq 40); do [ "$(pgrep -x xde-bar)" != "$B1" ] && break; sleep 0.1; done
check "the bar obeys a normal kill" "! kill -0 $B1 2>/dev/null"
check "and comes back" wait_up
check "started programs do not inherit blocked signals" "grep -q 'SigBlk:.0000000000000000' /proc/$(pgrep -x xde-bar)/status"
kill $XDE_PID; sleep 0.7; wait $XDE_PID; RC=$?
check "sign out ends cleanly (exit $RC)" "[ $RC = 0 ]"
check "sign out does not bring it back" "! alive && ! kill -0 $XDE_PID 2>/dev/null"
# a bar that cannot live: count the starts in 4 s
printf '#!/bin/sh\necho x >>/tmp/starts\nexit 1\n' >/tmp/badbar; chmod +x /tmp/badbar
export XDE_BAR=/tmp/badbar; xde_start; sleep 4; N=$(wc -l </tmp/starts)
check "a broken bar is retried with growing pauses ($N starts in 4 s)" "[ $N -ge 3 ] && [ $N -le 7 ]"
check "xde idle meanwhile" "kill -0 $XDE_PID"
kill $XDE_PID; sleep 0.4
export XDE_BAR=none; xde_start; sleep 0.8
check "XDE_BAR=none stays without a bar" "! alive"
summary

# Settings > About: facts, and the update with its log on the screen (look, approve, install, restart).
source /proj/tests/lib.sh; source /proj/tests/update-lib.sh
export XDE_REBOOT_CMD='touch /tmp/rebooted' XDE_LOGOUT_CMD='touch /tmp/signedout'
printf '#!/bin/sh\necho "$1" > /tmp/opened\n' > $F/xdg-open; chmod +x $F/xdg-open
echo 'theme = void' > $XDG_CONFIG_HOME/xplora-de/xde.conf
xde_start; export XDE_PID # Settings gets it from the session
for i in $(seq 50); do dump | grep -q "^layer.xde-bar" && break; sleep 0.1; done
open(){ /proj/build/xde-settings about >/tmp/set.log 2>&1 & SP=$!; wait_win Settings; sleep 0.6; }
L=$HOME/.local/state/xplora-de/update.log
has(){ grep -q "^$1 " $XDE_SETTINGS_HITS; }
until_hit(){ for i in $(seq 60); do has $1 && return 0; sleep 0.1; done; return 1; }
open; grim $OUT/t81-about.png
check "page opens with the button, no update text" "has 9000 && ! has 9001 && ! has 9003"
press 9005; check "source code link opens GitHub" "[ \"\$(cat /tmp/opened)\" = https://github.com/Kxinha/XploraDE ]"
press 9006; check "mirror link opens GitLab" "[ \"\$(cat /tmp/opened)\" = https://gitlab.com/kxinha/XploraDE ]"
ctl cursor 800 300; ctl scroll 60; sleep 0.3; grim $OUT/t81-computer.png; ctl scroll -60; sleep 0.3
press 9000; until_hit 9001; grim $OUT/t81-available.png
check "check finds the version and waits for approval" "has 9001 && has 9002 && ! has 9000 && [ ! -e /tmp/installed ]"
press 9002; check "Not now: back to the start" "has 9000 && ! has 9001"
press 9000; until_hit 9001; echo 1.3 > /tmp/step
press 9001; sleep 0.8; grim $OUT/t81-installing.png
check "installing: no button to press twice" "! has 9000 && ! has 9001 && ! has 9003"
# close the window in the middle: the update goes on, and a new window finds it
kill $SP; sleep 0.2; open; grim $OUT/t81-reopened.png
check "window closed and opened again: still installing" "! has 9000 && ! grep -q '^@exit' $L"
until_hit 9003; grim $OUT/t81-done.png
check "installed, package is the published one" "[ \"\$(cat /tmp/installed)\" = $SUM ] && grep -q '^@done 9.9.9' $L && grep -q '^@exit 0' $L"
check "nothing restarts by itself" "[ ! -e /tmp/rebooted ] && [ ! -e /tmp/signedout ]"
press 9004; check "Sign out" "[ -e /tmp/signedout ]"
press 9003; check "Restart now" "[ -e /tmp/rebooted ]"
kill $SP; sleep 0.3; open; check "opened again: still says a restart is missing" "has 9003 && ! has 9000"
kill $SP; sleep 0.3; touch -d '1 hour ago' $L; open; check "an update from before this session is old news" "has 9000 && ! has 9003"
# logs left by another day, whose process number now belongs to another program
sleep 60 & OTHER=$!
kill $SP; sleep 0.3; printf '@pid %s\n@installing 9.9.9\n@done 9.9.9\n@exit 0\n' $OTHER > $L; touch -d '1 hour ago' $L; open
check "finished one, number taken by another program: old news too" "has 9000 && ! has 9003"
kill $SP; sleep 0.3; printf '@pid %s\n@installing 9.9.9\n' $OTHER > $L; touch -d '1 hour ago' $L; open
check "one cut in the middle (power gone): not stuck on installing" "has 9000 && ! has 9003"
kill $OTHER
# failure: the reason is on the page and it can be tried again
touch /tmp/no-password; press 9000; until_hit 9001; press 9001; until_hit 9000; sleep 0.3; grim $OUT/t81-failed.png
check "password refused: button to try again" "has 9000 && grep -q '^@exit 1' $L"
T0=$(awk '{print $14+$15}' /proc/$SP/stat); sleep 3; T1=$(awk '{print $14+$15}' /proc/$SP/stat)
check "idle again afterwards ($T0 = $T1 ticks)" "[ $T0 = $T1 ]"
kill $WEB; ctl quit
summary

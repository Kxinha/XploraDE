# 5.9 Settings: Default apps (what xdg-open really opens), Startup apps, Power & lock, night light, desktops.
source /proj/tests/lib.sh
export XDG_CURRENT_DESKTOP=XploraDE XDG_DATA_HOME=/tmp/data XDE_SETTINGS_HITS=/tmp/hits
A=$XDG_DATA_HOME/applications; mkdir -p $A $XDG_CONFIG_HOME/autostart
C=$XDG_CONFIG_HOME/xplora-de/xde.conf
app(){ printf '[Desktop Entry]\nType=Application\nName=%s\nExec=%s\nIcon=foot\nMimeType=%s\nCategories=%s\n' "$2" "$3" "$4" "$5" > $A/$1.desktop; }
app webone "Web One" "/tmp/open-it one %u" "text/html;x-scheme-handler/http;x-scheme-handler/https;" Network
app webtwo "Web Two" "/tmp/open-it two %U" "text/html;x-scheme-handler/http;x-scheme-handler/https;application/pdf;" Network
app filesx "Files X" "/tmp/open-it files %f" "inode/directory;" System
app termx "Term X" "/tmp/termx --flag" "" "System;TerminalEmulator;"
app needterm "Needs Terminal" "touch /tmp/inside-term" "" Utility; echo Terminal=true >> $A/needterm.desktop
printf '#!/bin/sh\necho "$*" > /tmp/opened\n' > /tmp/open-it; chmod +x /tmp/open-it
printf '#!/bin/sh\necho "$@" > /tmp/termargs\nwhile [ "$1" != -e ]; do shift; done; shift; exec "$@"\n' > /tmp/termx; chmod +x /tmp/termx
printf '[Default Applications]\nx-scheme-handler/https=webone.desktop\ntext/html=webone.desktop\n' > $XDG_CONFIG_HOME/mimeapps.list
cp $XDG_CONFIG_HOME/mimeapps.list /tmp/kde.list
printf '[Desktop Entry]\nType=Application\nName=Chat\nExec=chat --minimized\n' > $XDG_CONFIG_HOME/autostart/chat.desktop
xde_start
for i in $(seq 50); do dump | grep -q "^layer.xde-bar" && break; sleep 0.1; done
/proj/build/xde-settings defaults >/tmp/set.log 2>&1 & wait_win Settings; sleep 0.5
f(){ IFS=$'\t' read _ _ X Y _ <<<"$(win Settings)"; }
f
# press ID [scrolls first]: clicks the middle of that control
press(){ read _ hx hy hw hh <<<"$(grep "^$1 " /tmp/hits)"; [ -n "$hw" ] || { echo "no hit $1"; return 1; }; ctl cursor $((X+hx+hw/2)) $((Y+32+hy+hh/2)); ctl press 0; ctl release 0; sleep 0.35; }
val(){ grep "^$1 " $C | tail -1 | cut -d= -f2 | tr -d ' '; }
grim $OUT/t75-defaults.png
press 2000; grim $OUT/t75-browser.png
# the list is by name: find the hit of Web Two (radio rows are 3000+index in the sorted list of all programs)
n=$(grep -c '^3[0-9][0-9][0-9] ' /tmp/hits); check "browser list shows both browsers ($n)" "[ $n = 2 ]"
press $(grep '^3[0-9][0-9][0-9] ' /tmp/hits | sort -n | tail -1 | cut -d' ' -f1)
check "xdg-mime sees the new browser here" "[ $(xdg-mime query default x-scheme-handler/https) = webtwo.desktop ]"
check "KDE's own choice is untouched" "cmp -s /tmp/kde.list $XDG_CONFIG_HOME/mimeapps.list"
check "types the program does not support are not given to it" "! grep -q xhtml $XDG_CONFIG_HOME/xplorade-mimeapps.list"
rm -f /tmp/opened; xdg-open "https://example.org/a?b=1&c=2"; sleep 0.5
check "xdg-open opens it ($(cat /tmp/opened))" "[ \"$(cat /tmp/opened)\" = 'two https://example.org/a?b=1&c=2' ]"
press 2000; press 2050
check "same as my other desktops: back to KDE's choice" "[ $(xdg-mime query default x-scheme-handler/https) = webone.desktop ]"
# terminal: used by programs that need one
press 2003; grim $OUT/t75-term.png
T=$(grep '^3[0-9][0-9][0-9] ' /tmp/hits | sort -n | tail -4 | cut -d' ' -f1); for t in $T; do :; done
for t in $T; do press $t; [ "$(val terminal)" = "/tmp/termx--flag" ] && break; press 2003; done
check "terminal saved with its options ($(grep ^terminal $C))" "grep -q '^terminal = /tmp/termx --flag$' $C"
rm -f /tmp/opened; wtype -M logo -k e -m logo; sleep 0.8
check "Super+E opens the default file manager ($(cat /tmp/opened 2>/dev/null))" "grep -q '^files' /tmp/opened"
wtype -k Super_L; sleep 0.4; wtype "needs term"; sleep 0.3; wtype -k Return; sleep 0.8
check "programs that need a terminal use the chosen one ($(cat /tmp/termargs 2>/dev/null))" "[ -e /tmp/inside-term ] && grep -q -- '^--flag -e /bin/sh -c' /tmp/termargs"
# startup
ctl focus Settings; press 110; grim $OUT/t75-startup.png
check "startup page lists the program" "grep -q '^2200 ' /tmp/hits"
press 2200; check "turned off here only" "grep -qx chat.desktop $XDG_CONFIG_HOME/xplora-de/autostart.off && ! grep -qi hidden $XDG_CONFIG_HOME/autostart/chat.desktop"
press 2200; check "and on again" "! grep -q chat $XDG_CONFIG_HOME/xplora-de/autostart.off"
press 2060; sleep 0.3; grim $OUT/t75-add.png
press $(grep '^3[0-9][0-9][0-9] ' /tmp/hits | sort -n | head -1 | cut -d' ' -f1)
N=$(grep -l X-XploraDE-Startup $XDG_CONFIG_HOME/autostart/*.desktop); check "program added for this desktop only ($(basename "$N"))" "grep -q '^OnlyShowIn=XploraDE;' '$N'"
D=$(grep '^24[0-9][0-9] ' /tmp/hits | head -1 | cut -d' ' -f1); press $D; check "Remove takes only that one out" "[ ! -e '$N' ] && [ -e $XDG_CONFIG_HOME/autostart/chat.desktop ]"
# power
press 111; grim $OUT/t75-power.png
press 2100; check "screen off 10 min -> 5 ($(val idle_screen_off))" "[ $(val idle_screen_off) = 5 ]"
sleep 0.3; check "the compositor took it" "dump | grep -q $'^idle\t5\t'"
for i in 1 2 3 4; do press 2100; done; check "goes down to 1 and stops ($(val idle_screen_off))" "[ $(val idle_screen_off) = 1 ]"
press 2104; check "sleep: from Never to 3 hours ($(val idle_suspend))" "[ $(val idle_suspend) = 180 ]"
press 2105; check "and back to Never" "[ $(val idle_suspend) = 0 ]"
press 2106; check "lock before sleeping off" "[ $(val lock_on_sleep) = 0 ]"
# night light at the end of the Display page
press 100; ctl cursor $((X+600)) $((Y+400)); ctl scroll 400; sleep 0.4; grim $OUT/t75-night.png
press 2111; check "night light on" "[ $(val night_light) = on ] && dump | grep -q $'^night\t1\t4000'"
ctl cursor $((X+600)) $((Y+400)); ctl scroll 400; sleep 0.3; press 2120; check "warmer" "[ $(val night_temp) = 3750 ]"
press 2112; ctl cursor $((X+600)) $((Y+400)); ctl scroll 400; sleep 0.3; grim $OUT/t75-night2.png; press 2123; check "schedule starts at 20:30" "grep -q '^night_from = 20:30' $C"
press 105; ctl cursor $((X+600)) $((Y+400)); ctl scroll 90; sleep 0.4; grim $OUT/t75-taskbar.png
press 2130; check "3 desktops" "[ $(val workspaces) = 3 ] && dump | grep -q $'^ws\t1\t3'"
grep -i "error\|warn" /tmp/set.log | head
summary

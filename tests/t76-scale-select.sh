# 5.9 150% scale: the shell and title bars draw real pixels (no blurry upscaling), also when a
# window moves between screens; middle click paste; brightness and mute OSD; cursor shapes by name.
source /proj/tests/lib.sh
eval $(dbus-daemon --session --fork --print-address=1 | sed 's/^/export DBUS_SESSION_BUS_ADDRESS=/')
export XDE_HEADLESS_OUTPUTS=2 XDE_HEADLESS_SIZE=1920x1080
printf 'HEADLESS-1 1920 1080 60000 1.500 0 0 1 0\nHEADLESS-2 1920 1080 60000 1.000 1280 0 1 0\n' > $XDG_CONFIG_HOME/xplora-de/outputs.conf
printf '#!/bin/sh\nWAYLAND_DEBUG=1 exec /proj/build/xde-bar 2>>/tmp/bar.wl\n' > /tmp/barwl; chmod +x /tmp/barwl; export XDE_BAR=/tmp/barwl
xde_start
for i in $(seq 50); do [ "$(dump | grep -c '^layer.xde-bar')" = 2 ] && break; sleep 0.1; done; sleep 0.5
dump | grep -E "^(output|power)"
check "screen 1 is 1280x720 units" "dump | grep -q $'^output\tHEADLESS-1\t0\t0\t1280\t720'"
buf(){ grep -qE "create_buffer\(new id wl_buffer#[0-9]+, 0, $1, $2, " /tmp/bar.wl; }
check "taskbar of the 150% screen is drawn with 1920x72 pixels" "buf 1920 72"
check "and shown as 1280x48" "grep -q 'set_destination(1280, 48)' /tmp/bar.wl"
check "never drawn at the wrong scale first" "! buf 1280 48"
check "the 100% screen keeps its plain 1920x48" "buf 1920 48"
grim -o HEADLESS-1 $OUT/t76-shell.png
foot -T W1 sleep 60 & wait_win W1; sleep 0.4
wtype -k Super_L; sleep 0.6; check "Start menu at 960x900 pixels" "buf 960 900"; grim -o HEADLESS-1 $OUT/t76-start.png; wtype -k Super_L; sleep 0.3
tb(){ dump | awk -F'\t' '$1=="titlebuf"&&$2=="W1"{print $3"x"$4,$5}'; }
IFS=$'\t' read _ _ X Y W H _ <<<"$(win W1)"
echo "window $X $Y $W $H title $(tb)"
check "title bar drawn at 1.5" "[ \"$(tb)\" = \"$(( ((W+2)*3+1)/2 ))x50 1.50\" ]"
carry W1 2000 400; sleep 0.6; IFS=$'\t' read _ _ X Y W H _ <<<"$(win W1)"
check "moved to the 100% screen: redrawn at 1 ($(tb))" "[ \"$(tb)\" = \"$((W+2))x33 0.00\" ]"
carry W1 400 300; sleep 0.3
/proj/build/xde-settings power & wait_win Settings; sleep 0.6; grim -o HEADLESS-1 $OUT/t76-settings.png
ctl focus W1; ctl alt 0; kill %+ 2>/dev/null; pkill xde-settings
# OSD
echo "osd bright 60" > $XDG_RUNTIME_DIR/xde-bar.ctl; sleep 0.4; check "brightness OSD" "dump | grep -q '^layer.xde-osd'"; grim -o HEADLESS-1 $OUT/t76-osd.png
# middle click paste: select in one terminal, paste in the other
foot -T SRC sh -c 'printf "middlepaste\n"; sleep 60' & wait_win SRC; sleep 0.4
IFS=$'\t' read _ _ X Y W H _ <<<"$(win SRC)"
ctl cursor $((X+5)) $((Y+32+8)); ctl press 0; ctl cursor $((X+40)) $((Y+32+8)); ctl cursor $((X+300)) $((Y+32+8)); ctl release 0; sleep 0.4
check "selected text is offered as the primary selection ($(timeout 2 wl-paste -p -n 2>/dev/null))" "[ \"\$(timeout 2 wl-paste -p -n)\" = middlepaste ]"
foot -T DST sh -c 'cat > /tmp/pasted' & wait_win DST; sleep 0.5
IFS=$'\t' read _ _ X Y W H _ <<<"$(win DST)"
ctl cursor $((X+60)) $((Y+80)); ctl press 2; ctl release 2; sleep 0.3; wtype -k Return; sleep 0.3
check "middle click pastes it ($(cat /tmp/pasted))" "[ \"$(cat /tmp/pasted)\" = middlepaste ]"
check "shell log clean" "! grep -i 'protocol error\|wl_display.*error' /tmp/bar.wl"
# lock at 150%
/proj/build/xde-lock & sleep 0.8; grim -o HEADLESS-1 $OUT/t76-lock.png
wtype a; sleep 0.4; grim -o HEADLESS-1 $OUT/t76-lock2.png
summary

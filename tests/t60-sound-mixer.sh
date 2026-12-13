# Sound flyout: microphone slider + mute, input device choice, per app volume mixer.
source /proj/tests/lib.sh
eval $(dbus-daemon --session --fork --print-address=1 | sed 's/^/export DBUS_SESSION_BUS_ADDRESS=/')
export XDE_NO_DESKTOP=1
pipewire >/tmp/pw.log 2>&1 & sleep 0.5
wireplumber >/tmp/wp.log 2>&1 & sleep 1
pw-cli create-node adapter '{ factory.name=support.null-audio-sink node.name=alto node.description="Speakers" media.class=Audio/Sink audio.position=[FL FR] object.linger=true }' >/dev/null
for n in "mic1:Mic One" "mic2:Mic Two"; do
  pw-cli create-node adapter "{ factory.name=support.null-audio-sink node.name=${n%%:*} node.description=\"${n#*:}\" media.class=Audio/Source audio.position=[MONO] object.linger=true }" >/dev/null
done
sleep 0.5
M1=$(wpctl status | awk '/Mic One/ {for(i=1;i<=NF;i++) if ($i ~ /^[0-9]+\.$/) {sub(/\./,"",$i); print $i; exit}}')
echo "mic1 node $M1"
pw-cat --playback --raw --format s16 --rate 48000 --channels 2 -P '{ application.name=TestApp media.name=Song }' - < /dev/zero 2>/dev/null &
sleep 0.5
xde_start
for i in $(seq 50); do dump | grep -q $'^layer\txde-bar' && break; sleep 0.1; done
sleep 0.8
geom(){ echo "geom /tmp/geom" > $XDG_RUNTIME_DIR/xde-bar.ctl; sleep 0.2; cat /tmp/geom; }
g(){ geom | awk -F'\t' -v k=$1 -v c=$2 '$1==k{print $c}'; }
lay(){ dump | awk -F'\t' -v key="$1" '$1=="layer" && $2==key {print $4,$5,$6,$7}'; }
click(){ ctl cursor $1 $2; ctl press 0; ctl release 0; sleep 0.4; }
geom | grep -E "^(mic|app|sinks)"
check "bar sees 2 microphones and the TestApp stream" '[ "$(g mic 2)" = 2 ] && [ "$(g app 3)" = TestApp ]'
click $(g qs 2) 696
read FX FY FW FH <<<"$(lay xde-quicksettings)"
read _ SY MY OUTY MICY APPY X0 X1 <<<"$(geom | grep '^qsl' | tr '\t' ' ')"
echo "flyout $FX $FY $FW $FH rows $SY $MY $OUTY $MICY $APPY"
check "flyout has a mic row and three lists" '[ "$MY" -gt 0 ] && [ "$APPY" -gt "$MICY" ] && [ "$MICY" -gt "$OUTY" ]'
grim $OUT/t60-flyout.png
click $((FX + X0 + (X1 - X0) / 4)) $((FY + MY))
check "mic slider sets 25% ($(g mic 4))" '[ "$(g mic 4)" = 0.25 ] && wpctl get-volume $M1 | grep -q "0.25"'
click $((FX + 28)) $((FY + MY))
check "mic button mutes the microphone" '[ "$(g mic 5)" = 1 ] && wpctl get-volume $M1 | grep -q MUTED'
click $((FX + 100)) $((FY + MICY + 40 + 20))
check "second microphone becomes the default" '[ "$(g mic 3)" = 1 ] && pw-metadata 0 default.configured.audio.source | grep -q mic2'
read _ SY MY OUTY MICY APPY X0 X1 <<<"$(geom | grep '^qsl' | tr '\t' ' ')"
read FX FY FW FH <<<"$(lay xde-quicksettings)"
click $((FX + X0 + (X1 - X0) / 2)) $((FY + APPY + 26))
check "app slider sets TestApp to 50% ($(g app 4))" '[ "$(g app 4)" = 0.50 ]'
click $((FX + 30)) $((FY + APPY + 20))
check "app icon mutes only TestApp" '[ "$(g app 5)" = 1 ] && [ "$(g vol 3)" = 0 ]'
grim $OUT/t60-flyout-set.png
wtype -k Escape; sleep 0.3
/proj/build/xde-settings sound >/tmp/set.log 2>&1 &
wait_win Settings; sleep 0.8
IFS=$'\t' read _ _ X Y W H _ <<<"$(win Settings)"
grim $OUT/t60-settings.png
ctl quit; wait $XDE_PID
summary

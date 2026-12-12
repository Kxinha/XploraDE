# 2.2 volume + output via PipeWire/WirePlumber: speaker in the bar, quick settings, OSD, keys.
source /proj/tests/lib.sh
eval $(dbus-daemon --session --fork --print-address=1 | sed 's/^/export DBUS_SESSION_BUS_ADDRESS=/')
pipewire >/tmp/pw.log 2>&1 & PWP=$!; sleep 0.5
wireplumber >/tmp/wp.log 2>&1 & sleep 1
for n in "alto:Alto-falantes" "fone:Fones de ouvido"; do
  pw-cli create-node adapter "{ factory.name=support.null-audio-sink node.name=${n%%:*} node.description=\"${n#*:}\" media.class=Audio/Sink audio.position=[FL FR] object.linger=true }" >/dev/null
done
wpctl set-volume @DEFAULT_AUDIO_SINK@ 0.60; sleep 0.5   # wpctl uses the cubic UI scale too
xde_start
for i in $(seq 50); do dump | grep -q "^layer.xde-bar" && break; sleep 0.1; done
sleep 0.5
geom(){ echo "geom /tmp/geom" > $XDG_RUNTIME_DIR/xde-bar.ctl; sleep 0.2; cat /tmp/geom; }
g(){ geom | awk -F'\t' -v k=$1 -v c=$2 '$1==k{print $c}'; }
lin(){ wpctl get-volume @DEFAULT_AUDIO_SINK@ | awk '{print $2}'; }
check "bar sees 2 sinks, volume 0.60 ($(g vol 2))" "[ $(g sinks 2) = 2 ] && [ $(g vol 2) = 0.60 ]"
QX=$(g qs 2)
grim $OUT/t22-bar.png
ctl cursor $QX 696; ctl press 0; ctl release 0; sleep 0.4
lay(){ dump | grep $'^layer\t'$1; }
IFS=$'\t' read _ _ _ FX FY FW FH _ <<<"$(lay xde-quicksettings)"
check "speaker click opens quick settings ($FX,$FY ${FW}x$FH)" "[ -n \"$FW\" ] && [ $FW = 360 ] && [ $((FX+FW)) = 1268 ] && [ $((FY+FH)) = 660 ]"
grim $OUT/t22-flyout.png
# slider: x0 = 20+40, x1 = 360-20-44, center row y = 24+20
ctl cursor $((FX+60+(296-60)/2)) $((FY+44)); ctl press 0; ctl release 0; sleep 0.4
check "slider at 50% -> wpctl 0.50 ($(lin), linear on the wire = 0.125)" "[ $(lin) = 0.50 ]"
ctl cursor $((FX+36)) $((FY+44)); ctl press 0; ctl release 0; sleep 0.4
check "speaker button mutes" "wpctl get-volume @DEFAULT_AUDIO_SINK@ | grep -q MUTED && [ $(g vol 3) = 1 ]"
grim $OUT/t22-muted.png
ctl press 0; ctl release 0; sleep 0.3
# second output row: 24+40+24+28 = 116, rows of 40
ctl cursor $((FX+100)) $((FY+116+40+20)); ctl press 0; ctl release 0; sleep 0.8
check "click output switches default to fone" "wpctl inspect @DEFAULT_AUDIO_SINK@ | grep -q 'node.name = \"fone\"' && [ $(g sinks 3) = 1 ]"
grim $OUT/t22-switched.png
wpctl set-volume @DEFAULT_AUDIO_SINK@ 0.80; sleep 0.4
check "external change reflected (0.80 = $(g vol 2))" "[ $(g vol 2) = 0.80 ]"
wtype -k Escape; sleep 0.3
check "Esc closes quick settings" "[ -z \"\$(lay xde-quicksettings)\" ]"
wtype -k XF86AudioRaiseVolume; sleep 0.4
check "volume key +2% (0.82 = $(g vol 2)) and OSD shown" "[ $(g vol 2) = 0.82 ] && [ -n \"\$(lay xde-osd)\" ]"
IFS=$'\t' read _ _ _ OX OY OW OH _ <<<"$(lay xde-osd)"
check "OSD bottom center ($OX,$OY ${OW}x$OH)" "[ $((OX+OW/2)) = 640 ] && [ $((OY+OH)) = 648 ]"
grim $OUT/t22-osd.png
wtype -k XF86AudioMute; sleep 0.3
check "mute key" "[ $(g vol 3) = 1 ]"
wtype -k XF86AudioMute; wtype -k XF86AudioLowerVolume; sleep 0.3
check "lower key (0.80)" "[ $(g vol 2) = 0.80 ]"
sleep 1.8
check "OSD hides after 1.5 s" "[ -z \"\$(lay xde-osd)\" ]"
ctl cursor $QX 696; ctl scroll -15; sleep 0.3
check "wheel up on speaker +2% (0.82)" "[ $(g vol 2) = 0.82 ]"
for th in win11-dark dark; do echo "theme = $th" > $XDG_CONFIG_HOME/xplora-de/xde.conf; sleep 0.3
  ctl cursor $QX 696; ctl press 0; ctl release 0; sleep 0.4; grim $OUT/t22-$th.png; wtype -k Escape; sleep 0.2; done
BP=$(pgrep -x xde-bar)
echo "INFO bar threads: $(ls /proc/$BP/task | wc -l) ($(cat /proc/$BP/task/*/comm | tr '\n' ' '))"
check "bar has 1 thread with PipeWire connected" "[ $(ls /proc/$BP/task | wc -l) = 1 ]"
T0=$(awk '{print $14+$15}' /proc/$BP/stat); sleep 3; T1=$(awk '{print $14+$15}' /proc/$BP/stat)
check "bar idle 0 ticks" "[ $T0 = $T1 ]"
kill $PWP; sleep 0.5
check "bar survives PipeWire exit" "kill -0 $BP"
ctl quit
summary

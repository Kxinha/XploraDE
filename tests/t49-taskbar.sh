# Real SNI, mock NetworkManager, PipeWire and two outputs on private buses.
source /proj/tests/lib.sh
export DBUS_SESSION_BUS_ADDRESS=$(dbus-daemon --session --fork --print-address=1)
export DBUS_SYSTEM_BUS_ADDRESS=$(dbus-daemon --session --fork --print-address=1)
python3 -m dbusmock --system --template networkmanager >/tmp/nm.log 2>&1 &
for i in $(seq 50); do busctl --system status org.freedesktop.NetworkManager >/dev/null 2>&1 && break; sleep 0.1; done
python3 /proj/tests/fakenm.py setup >/dev/null
pipewire >/tmp/pw.log 2>&1 & sleep 0.5
wireplumber >/tmp/wp.log 2>&1 & sleep 1
pw-cli create-node adapter '{ factory.name=support.null-audio-sink node.name=test media.class=Audio/Sink audio.position=[FL FR] object.linger=true }' >/dev/null
export XDE_HEADLESS_OUTPUTS=2
xde_start
sleep 1
geom(){ echo "geom /tmp/geom" > $XDG_RUNTIME_DIR/xde-bar.ctl; sleep 0.15; cat /tmp/geom; }
pos(){ geom | awk -v key="$1" '$1=="module" && $2==key {print $3}'; }
click(){ ctl cursor "$1" "$2"; ctl press 0; ctl release 0; sleep 0.15; }
lay(){ dump | awk -v key="$1" '$1=="layer" && $2==key {print $4,$5,$6,$7}'; }
at(){ click $((X+$1)) $((Y+$2)); }
geom
N=$(pos network); A=$(pos sound); B=$(pos bell); C=$(pos clock)
check "separate network and speaker buttons" '[ "$N" -gt 0 ] && [ "$A" -gt "$N" ]'
click "$N" 696
read X Y W H <<<"$(lay xde-quicksettings)"
grim -o HEADLESS-1 "$OUT/t49-network.png"
check "network panel without audio" '[ "$H" -gt 180 ] && [ "$H" -lt 360 ]'
click "$A" 696
read X Y W H <<<"$(lay xde-quicksettings)"
check "speaker opens only sound controls" '[ "$H" = 172 ]'
grim -o HEADLESS-1 "$OUT/t49-sound.png"
click $((1280+C)) 696
read X Y W H <<<"$(lay xde-calendar)"
check "calendar opens on the clicked bar" '[ "$X" -ge 1280 ] && [ -z "$(lay xde-quicksettings)" ]'
grim -g '2140,265 420x455' "$OUT/t49-calendar.png"
at 316 26
check "go to next month" 'geom | grep -q "^panel.1.1."'
at 220 26
check "today" 'geom | grep -q "^panel.1.0."'
wtype -k Escape
check "calendar closes on escape" '[ -z "$(lay xde-calendar)" ]'
notify-send -t 400 -a Test "First" "Temporary toast"
sleep 0.7
check "expired toast in history and unread" 'geom | grep -q "^panel.0.0.1.1"'
notify-send -t 0 -a Test "Second" "Still active"
click $((1280+B)) 696
read X Y W H <<<"$(lay xde-center)"
check "bell opens history and marks read" '[ "$X" -ge 1280 ] && geom | grep -q "^panel.2.0.2.0" && [ -z "$(lay xde-notifications)" ]'
grim -g '2140,265 420x455' "$OUT/t49-center.png"
at 288 26
check "clear all" 'geom | grep -q "^panel.2.0.0.0"'
wtype -k Escape
QT_QPA_PLATFORM=wayland copyq >/tmp/copyq.log 2>&1 &
for i in $(seq 32); do geom | grep -iq '^ti.*copyq' && break; sleep 0.15; done
ctl cursor 260 696; ctl press 1; ctl release 1; sleep 0.3
read X Y W H <<<"$(lay xde-customize)"
check "right click opens taskbar preferences" '[ "$W" = 352 ]'
grim -g '860,265 420x455' "$OUT/t49-preferences.png"
at 280 304
check "move bell left of clock" '[ "$(pos bell)" -lt "$(pos clock)" ]'
at 216 304
check "hide the clock" '[ "$(pos clock)" = 0 ]'
at 216 304
at 78 340
check "left align Start" '[ "$(pos start)" = 28 ]'
at 262 28
at 222 66
check "hide a real SNI behind the chevron" 'geom | grep -q "^ti.0.*\\^" && ! geom | grep -iq "^ti.*copyq"'
grim -g '860,265 420x455' "$OUT/t49-tray.png"
cat "$XDG_CONFIG_HOME/xplora-de/bar.conf"
at 222 66
check "pin it back to the bar" 'geom | grep -iq "^ti.*copyq"'
wtype -k Escape
ctl quit; wait $XDE_PID
xde_start; sleep 1
check "order and alignment survive restart" '[ "$(pos start)" = 28 ] && [ "$(pos bell)" -lt "$(pos clock)" ]'
ctl quit; wait $XDE_PID
summary

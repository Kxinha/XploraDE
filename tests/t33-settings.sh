# 3.3 Settings app: pages, theme + wallpaper via xde.conf, monitors via wlr-output-management (saved and restored),
# Bluetooth / network / sound through the same mocks as the bar tests.
source /proj/tests/lib.sh
export XDE_HEADLESS_OUTPUTS=2
eval $(dbus-daemon --session --fork --print-address=1 | sed 's/^/export DBUS_SESSION_BUS_ADDRESS=/')
export DBUS_SYSTEM_BUS_ADDRESS=$(dbus-daemon --session --fork --print-address=1)
python3 -m dbusmock --system --template networkmanager >/tmp/nm.log 2>&1 & NMP=$!
python3 -m dbusmock --system --template bluez5 >/tmp/bz.log 2>&1 & BZP=$!
for i in $(seq 50); do busctl --system status org.bluez >/dev/null 2>&1 && busctl --system status org.freedesktop.NetworkManager >/dev/null 2>&1 && break; sleep 0.1; done
python3 /proj/tests/fakenm.py setup >/dev/null
M="busctl --system call org.bluez / org.bluez.Mock"
$M AddAdapter ss hci0 xde-pc >/dev/null; $M AddDevice sss hci0 11:22:33:44:55:01 "Mouse MX" >/dev/null
$M AddDevice sss hci0 11:22:33:44:55:02 "Fone JBL" >/dev/null; $M PairDevice ss hci0 11:22:33:44:55:01
pipewire >/tmp/pw.log 2>&1 & sleep 0.5; wireplumber >/tmp/wp.log 2>&1 & sleep 1
for n in "alto:Alto-falantes" "fone:Fones de ouvido"; do
  pw-cli create-node adapter "{ factory.name=support.null-audio-sink node.name=${n%%:*} node.description=\"${n#*:}\" media.class=Audio/Sink audio.position=[FL FR] object.linger=true }" >/dev/null
done
dbus-monitor --address $DBUS_SYSTEM_BUS_ADDRESS "type='method_call',destination='org.freedesktop.NetworkManager'" >/tmp/mon.log 2>&1 &
rm -f $XDG_CONFIG_HOME/xplora-de/outputs.conf $XDG_CONFIG_HOME/xplora-de/xde.conf
xde_start
for i in $(seq 50); do [ "$(dump | grep -c '^layer.xde-bar')" -ge 2 ] && break; sleep 0.1; done
mkdir -p $HOME/Pictures; grim -o HEADLESS-1 -t jpeg $HOME/Pictures/a.jpg
sleep 0.8
grim -o HEADLESS-1 $HOME/Pictures/b.png   # some content, the png path
python3 - <<'PY'
# a colorful gradient so the wallpaper is obvious in the shots
import struct, zlib, os
w, h = 640, 360
rows = b''.join(b'\0' + bytes(v for x in range(w) for v in (int(255*x/w), int(255*y/h), 160)) for y in range(h))
def chunk(t, d): return struct.pack('>I', len(d)) + t + d + struct.pack('>I', zlib.crc32(t + d) & 0xffffffff)
open(os.environ['HOME'] + '/Pictures/c.png', 'wb').write(b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 2, 0, 0, 0)) + chunk(b'IDAT', zlib.compress(rows)) + chunk(b'IEND', b''))
PY
f(){ IFS=$'\t' read _ _ X Y W H _ <<<"$(win Settings)"; }
click(){ ctl cursor $1 $2; ctl press 0; ctl release 0; sleep 0.4; }
at(){ click $((X + $1)) $((Y + 32 + $2)); }   # content coords (title bar is 32 px)
out(){ dump | awk -F'\t' -v n=$1 '$1=="output"&&$2==n'; }
ctl cursor 400 300
/proj/build/xde-settings personalization >/tmp/set.log 2>&1 & SP=$!
check "Settings opens as a normal window" "wait_win Settings"
sleep 0.6; f; echo "win $X $Y $W $H"
grim -o HEADLESS-1 $OUT/t33-perso.png
CW=$(( W - 340 < 980 ? W - 340 : 980 )); X0=300
at $((X0 + 20 + 200 + 90)) $((154 + 56)); sleep 0.6
check "theme card writes theme = win11-dark and the compositor follows" "grep -q '^theme = win11-dark' $XDG_CONFIG_HOME/xplora-de/xde.conf && dump | grep -q $'^theme\twin11-dark'"
grim -o HEADLESS-1 $OUT/t33-perso-dark.png
COLS=$(( (CW - 40 + 12) / 164 ))
TX(){ echo $((X0 + 20 + ($1 % COLS) * 164 + 76)); }; TY(){ echo $((316 + 64 + ($1 / COLS) * 98 + 43)); }
at $(TX 3) $(TY 3); sleep 0.8    # 0 = solid color, 1 a.jpg, 2 b.png, 3 c.png
check "wallpaper thumbnail writes wallpaper = c.png" "grep -q '^wallpaper = .*/c.png' $XDG_CONFIG_HOME/xplora-de/xde.conf && ! grep -q 'cannot read' $OUT/xde.log"
grim -o HEADLESS-2 $OUT/t33-wall-png.png
at $(TX 1) $(TY 1); sleep 0.8
check "a JPEG wallpaper too" "grep -q '^wallpaper = .*/a.jpg' $XDG_CONFIG_HOME/xplora-de/xde.conf && ! grep -q 'cannot read' $OUT/xde.log"
grim -o HEADLESS-2 $OUT/t33-wall-jpg.png
at $(TX 3) $(TY 3); sleep 0.6
# Display
at 150 $((124 + 0 * 40 + 20)); sleep 0.4
grim -o HEADLESS-1 $OUT/t33-display.png
SEL=$(dump | awk -F'\t' '$1=="output"{print $2}' | head -1)
at $((X0 + CW - 20 - 320 + 2 * 64 + 30)) $((484 + 32))   # 150%
at $((X0 + CW - 60)) $((564 + 16)); sleep 0.8               # Apply
dump | grep '^output'
SCALED=$(dump | awk -F'\t' '$1=="output"&&$5==853{print $2}')
check "scale 150% applied to one monitor (logical width 853: $SCALED)" "[ -n \"$SCALED\" ]"
check "setup saved to outputs.conf" "grep -q \"^$SCALED 1280 720 .* 1.500\" $XDG_CONFIG_HOME/xplora-de/outputs.conf"
f; echo "win after scale $X $Y $W $H"; grim -o HEADLESS-1 $OUT/t33-display-150.png; grim -o HEADLESS-2 $OUT/t33-display-150b.png
at $((X0 + CW - 40)) $((356 + 32)); grim -o HEADLESS-1 $OUT/t33-off-sel.png
at $((X0 + CW - 60)) $((564 + 16)); sleep 0.8
grim -o HEADLESS-1 $OUT/t33-off-applied.png; dump | grep "^output"
check "turning one monitor off takes it out of the layout" "[ \$(dump | awk -F'\t' '\$1==\"output\"&&\$5>0' | wc -l) = 1 ]"
f; at $((X0 + CW - 40)) $((356 + 32)); at $((X0 + CW - 60)) $((564 + 16)); sleep 0.8
check "and back on" "[ \$(dump | awk -F'\t' '\$1==\"output\"&&\$5>0' | wc -l) = 2 ]"
cat $XDG_CONFIG_HOME/xplora-de/outputs.conf
# Bluetooth
f; at 150 $((124 + 1 * 40 + 20)); sleep 0.6
grim -o HEADLESS-1 $OUT/t33-bt.png
check "Bluetooth page starts discovery" "busctl --system get-property org.bluez /org/bluez/hci0 org.bluez.Adapter1 Discovering | grep -q true"
at 400 $((196 + 0 * 64 + 32)); sleep 0.6
check "click on paired Mouse MX connects" "grep -q '^.* Connect$' /tmp/bz.log"
check "Settings did not register a second pairing agent" "[ \$(grep -c RegisterAgent /tmp/bz.log) = 1 ]"
# Rede
at 150 $((124 + 2 * 40 + 20)); sleep 0.6
grim -o HEADLESS-1 $OUT/t33-net.png
at 400 $((196 + 0 * 64 + 32)); sleep 0.4
wtype 'senha 456'; sleep 0.3
grim -o HEADLESS-1 $OUT/t33-net-pw.png
wtype -k Return; sleep 0.8
check "Wi-Fi password from Settings goes out in AddAndActivateConnection" "grep -A40 AddAndActivateConnection /tmp/mon.log | grep -q 'senha 456'"
# Som
at 150 $((124 + 4 * 40 + 20)); sleep 0.6
grim -o HEADLESS-1 $OUT/t33-sound.png
D0=$(wpctl inspect @DEFAULT_AUDIO_SINK@ | grep -o 'node.name = "[a-z]*"')
at 400 $((108 + 64 + 1 * 64 + 32)); sleep 0.8
D1=$(wpctl inspect @DEFAULT_AUDIO_SINK@ | grep -o 'node.name = "[a-z]*"')
check "picking the other output switches the default sink ($D0 -> $D1)" "[ \"$D0\" != \"$D1\" ]"
for th in win11-light dark; do echo "theme = $th" > $XDG_CONFIG_HOME/xplora-de/xde.conf; sleep 0.5; grim -o HEADLESS-1 $OUT/t33-sound-$th.png; done
check "Settings is one thread" "[ $(ls /proc/$SP/task | wc -l) = 1 ]"
sleep 1; T0=$(awk '{print $14+$15}' /proc/$SP/stat); sleep 3; T1=$(awk '{print $14+$15}' /proc/$SP/stat)
check "Settings idle 0 ticks" "[ $T0 = $T1 ]"
echo "settings PSS $(awk '/^Pss:/{print $2}' /proc/$SP/smaps_rollup) KB"
wtype -k Escape; sleep 0.5
check "Esc closes Settings" "! kill -0 $SP 2>/dev/null"
# restart the compositor: the saved monitor setup comes back
ctl quit; wait $XDE_PID
xde_start; sleep 1.2
dump | grep '^output'
check "after restart the 150% monitor is restored" "dump | awk -F'\t' -v n=$SCALED '\$1==\"output\"&&\$2==n&&\$5==853' | grep -q ."
# a monitor switched off stays off after a restart (the other one carries the session)
OTHER=$(dump | awk -F'\t' -v n=$SCALED '$1=="output"&&$2!=n{print $2}')
ctl quit; wait $XDE_PID
sed -i "/^$OTHER /d" $XDG_CONFIG_HOME/xplora-de/outputs.conf; echo "$OTHER 0 0 0 1.000 0 0 0" >> $XDG_CONFIG_HOME/xplora-de/outputs.conf
xde_start; sleep 1.2; dump | grep '^output'
check "after restart the monitor saved as off ($OTHER) stays off" "[ \$(dump | awk -F'\t' '\$1==\"output\"&&\$5>0' | wc -l) = 1 ]"
# but if it is the only screen, it comes on anyway
ctl quit; wait $XDE_PID
sed -i "s/^$SCALED .*/$SCALED 0 0 0 1.000 0 0 0/" $XDG_CONFIG_HOME/xplora-de/outputs.conf
xde_start; sleep 1.2; dump | grep '^output'
check "never zero screens: with both saved off, one still comes on" "[ \$(dump | awk -F'\t' '\$1==\"output\"&&\$5>0' | wc -l) -ge 1 ]"
summary

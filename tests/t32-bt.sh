# 3.2 Bluetooth: BlueZ client + pairing agent, against python-dbusmock's bluez5 template on a private system bus.
source /proj/tests/lib.sh
eval $(dbus-daemon --session --fork --print-address=1 | sed 's/^/export DBUS_SESSION_BUS_ADDRESS=/')
export DBUS_SYSTEM_BUS_ADDRESS=$(dbus-daemon --session --fork --print-address=1)
bz_up(){
  python3 -m dbusmock --system --template bluez5 >/tmp/bz.log 2>&1 & BZP=$!
  for i in $(seq 50); do busctl --system status org.bluez >/dev/null 2>&1 && break; sleep 0.1; done
  M="busctl --system call org.bluez / org.bluez.Mock"
  $M AddAdapter ss hci0 xde-pc >/dev/null
  $M AddDevice sss hci0 11:22:33:44:55:01 "Mouse MX" >/dev/null
  $M AddDevice sss hci0 11:22:33:44:55:02 "Fone JBL" >/dev/null
  $M AddDevice sss hci0 11:22:33:44:55:03 "Galaxy S24" >/dev/null
  $M PairDevice ss hci0 11:22:33:44:55:01
}
bz_up
D=/org/bluez/hci0/dev_11_22_33_44_55_
xde_start
for i in $(seq 50); do dump | grep -q "^layer.xde-bar" && break; sleep 0.1; done
sleep 0.6
geom(){ echo "geom /tmp/geom" > $XDG_RUNTIME_DIR/xde-bar.ctl; sleep 0.25; cat /tmp/geom; }
g(){ geom | awk -F'\t' -v k=$1 -v c=$2 '$1==k{print $c}'; }
devf(){ geom | awk -F'\t' -v s="$1" -v c=$2 '$1=="btdev"&&$3==s{print $c}'; }
lay(){ dump | grep $'^layer\t'$1; }
click(){ ctl cursor $1 $2; ctl press 0; ctl release 0; sleep 0.4; }
geom | grep -E "^bt"
check "bar sees the adapter on, 3 devices, paired one first" "[ $(g bt 2) = 1 ] && [ $(g bt 3) = 1 ] && [ $(g bt 5) = 3 ] && geom | grep -q $'^btdev\t0\tMouse MX\t1\t0'"
check "agent registered and made default" "grep -q 'RegisterAgent \"/org/xde/btagent\" \"KeyboardDisplay\"' /tmp/bz.log && grep -q RequestDefaultAgent /tmp/bz.log"
QX=$(g qs 2)
click $QX 696
IFS=$'\t' read _ _ _ FX FY FW FH _ <<<"$(lay xde-quicksettings)"
check "flyout open starts discovery" "[ $(g bt 4) = 1 ]"
grim $OUT/t32-list.png
# the bt section starts under the network part (no NM here, so at the top)
row(){ echo $((FY + 72 + $1 * 40 + 20)); }
click $((FX+120)) $(row 0); sleep 0.5
check "click on paired Mouse MX connects" "[ \"$(devf 'Mouse MX' 5)\" = 1 ] && grep -q 'Connect' /tmp/bz.log"
GY=$(geom | awk -F'\t' '$1=="btdev"&&$3=="Galaxy S24"{print $2}')
click $((FX+120)) $(row $GY); sleep 0.8
check "click on new Galaxy S24 pairs, trusts and connects" "[ \"$(devf 'Galaxy S24' 4)\" = 1 ] && [ \"$(devf 'Galaxy S24' 5)\" = 1 ] && busctl --system get-property org.bluez ${D}03 org.bluez.Device1 Trusted | grep -q true"
grim $OUT/t32-connected.png
# BlueZ asking the agent (we play bluetoothd): find the bar's connection
BP=$(pgrep -x xde-bar)
BN=$(busctl --system list --unique --no-legend | awk -v p=$BP '$2==p{print $1; exit}')
agent(){ busctl --system --timeout=20 call $BN /org/xde/btagent org.bluez.Agent1 "$@" >/tmp/ag.out 2>&1; echo $? >/tmp/ag.rc; }
ctl cursor 400 300; sleep 0.2
rm -f /tmp/ag.rc; agent RequestConfirmation ou ${D}02 123456 &
sleep 0.8
check "confirmation request shows the code in the flyout" "[ $(g bt 6) = 1 ] && [ $(g bt 7) = 123456 ] && [ -n \"$(lay xde-quicksettings)\" ]"
IFS=$'\t' read _ _ _ FX FY FW FH _ <<<"$(lay xde-quicksettings)"
grim $OUT/t32-confirm.png
# panel under Fone JBL row: buttons at panel y + 52
FJ=$(geom | awk -F'\t' '$1=="btdev"&&$3=="Fone JBL"{print $2}')
PY=$((FY + 72 + (FJ + 1) * 40 + 52 + 16))
click $((FX + 360 - 20 - 84 - 8 - 42)) $PY; sleep 0.5
check "Parear answers the agent call (rc 0)" "[ \"$(cat /tmp/ag.rc 2>/dev/null)\" = 0 ] && [ $(g bt 6) = 0 ]"
rm -f /tmp/ag.rc; agent RequestPinCode o ${D}02 &
sleep 0.8
click $((FX + 60)) $PY
wtype 0000; sleep 0.3
grim $OUT/t32-pin.png
wtype -k Return; sleep 0.5
check "PIN typed in the flyout goes back to BlueZ" "[ \"$(cat /tmp/ag.rc 2>/dev/null)\" = 0 ] && grep -q '\"0000\"' /tmp/ag.out"
rm -f /tmp/ag.rc; agent RequestPasskey o ${D}02 &
sleep 0.8
wtype -k Escape; sleep 0.5
check "Esc rejects (org.bluez.Error.Rejected)" "[ \"$(cat /tmp/ag.rc 2>/dev/null)\" != 0 ] && grep -qi rejected /tmp/ag.out"
rm -f /tmp/ag.rc; agent RequestConfirmation ou ${D}02 654321 &
sleep 0.6
busctl --system call $BN /org/xde/btagent org.bluez.Agent1 Cancel >/dev/null; sleep 0.4
check "Cancel from BlueZ closes the panel" "[ $(g bt 6) = 0 ]"
sleep 0.3
for th in win11-dark dark; do echo "theme = $th" > $XDG_CONFIG_HOME/xplora-de/xde.conf; sleep 0.4; grim $OUT/t32-$th.png; done
echo "theme = win11-light" > $XDG_CONFIG_HOME/xplora-de/xde.conf; sleep 0.3
IFS=$'\t' read _ _ _ FX FY FW FH _ <<<"$(lay xde-quicksettings)"
click $((FX + 360 - 40)) $((FY + 36)); sleep 0.6
check "switch powers the adapter off and hides the list" "[ $(g bt 3) = 0 ] && [ \"\$(busctl --system get-property org.bluez /org/bluez/hci0 org.bluez.Adapter1 Powered)\" = 'b false' ]"
grim $OUT/t32-off.png
IFS=$'\t' read _ _ _ FX FY FW FH _ <<<"$(lay xde-quicksettings)"
click $((FX + 360 - 40)) $((FY + 36)); sleep 0.6
check "and back on" "[ $(g bt 3) = 1 ] && [ $(g bt 5) = 3 ]"
wtype -k Escape; sleep 0.3
check "closing the flyout stops discovery" "[ $(g bt 4) = 0 ]"
kill $BZP; sleep 0.8
check "BlueZ gone: bar survives and hides Bluetooth" "kill -0 $BP && [ $(g bt 2) = 0 ]"
bz_up; sleep 1
check "BlueZ back: adapter seen, agent registered again" "[ $(g bt 2) = 1 ] && grep -q RegisterAgent /tmp/bz.log"
check "bar still 1 thread" "[ $(ls /proc/$BP/task | wc -l) = 1 ]"
sleep 1; T0=$(awk '{print $14+$15}' /proc/$BP/stat); sleep 3; T1=$(awk '{print $14+$15}' /proc/$BP/stat)
check "bar idle 0 ticks with BlueZ" "[ $T0 = $T1 ]"
summary

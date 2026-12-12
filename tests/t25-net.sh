# 2.5 network via NetworkManager D-Bus, against python-dbusmock's NM template on a private system bus.
source /proj/tests/lib.sh
eval $(dbus-daemon --session --fork --print-address=1 | sed 's/^/export DBUS_SESSION_BUS_ADDRESS=/')
export DBUS_SYSTEM_BUS_ADDRESS=$(dbus-daemon --session --fork --print-address=1)
python3 -m dbusmock --system --template networkmanager >/tmp/nm.log 2>&1 & NMP=$!
for i in $(seq 50); do busctl --system status org.freedesktop.NetworkManager >/dev/null 2>&1 && break; sleep 0.1; done
DEV=$(python3 /proj/tests/fakenm.py setup)
# record every NM method call the bar makes (to check the password really goes out)
dbus-monitor --address $DBUS_SYSTEM_BUS_ADDRESS "type='method_call',destination='org.freedesktop.NetworkManager'" >/tmp/mon.log 2>&1 &
xde_start
for i in $(seq 50); do dump | grep -q "^layer.xde-bar" && break; sleep 0.1; done
sleep 0.6
geom(){ echo "geom /tmp/geom" > $XDG_RUNTIME_DIR/xde-bar.ctl; sleep 0.25; cat /tmp/geom; }
g(){ geom | awk -F'\t' -v k=$1 -v c=$2 '$1==k{print $c}'; }
apf(){ geom | awk -F'\t' -v s="$1" -v c=$2 '$1=="ap"&&$3==s{print $c}'; }
lay(){ dump | grep $'^layer\t'$1; }
click(){ ctl cursor $1 $2; ctl press 0; ctl release 0; sleep 0.4; }
geom | grep -E "^(net|ap|vpn)"
check "bar sees NM, Wi-Fi on, 3 networks, nothing connected" "[ $(g net 2) = 1 ] && [ $(g net 4) = 1 ] && [ $(g net 5) = 3 ] && [ $(g net 3) = 0 ]"
check "sorted by signal, security and saved profile read" "geom | grep -q $'^ap\t0\tCasaKx\t82\t1\t0\t0' && geom | grep -q $'^ap\t2\tVizinho\t41\t1\t0\t1' && geom | grep -q $'^ap\t1\tCafeAberto\t63\t0'"
QX=$(g qs 2)
grim $OUT/t25-bar-off.png
click $QX 696
IFS=$'\t' read _ _ _ FX FY FW FH _ <<<"$(lay xde-quicksettings)"
check "quick settings opens with the network list ($FX,$FY ${FW}x$FH)" "[ -n \"$FW\" ] && [ $FW = 360 ]"
grim $OUT/t25-list.png
# rows: header 16..56, list from y=72, 40 px each
row(){ echo $((FY + 72 + $1 * 40 + 20)); }
click $((FX+120)) $(row 0)
sleep 0.3; IFS=$'\t' read _ _ _ _ _ _ FH2 _ <<<"$(lay xde-quicksettings)"
check "secured new network asks for the password inline (flyout grew $FH -> $FH2)" "[ $FH2 = $((FH+48)) ]"
wtype 'senha 123'; sleep 0.3
grim $OUT/t25-password.png
wtype -k Return; sleep 1
check "AddAndActivateConnection sent with ssid and psk" "grep -A40 AddAndActivateConnection /tmp/mon.log | grep -q 'senha 123' && grep -A40 AddAndActivateConnection /tmp/mon.log | grep -q wpa-psk"
geom | grep -E "^(net|ap)"; busctl --system get-property org.freedesktop.NetworkManager /org/freedesktop/NetworkManager/ActiveConnection/0 org.freedesktop.NetworkManager.Connection.Active SpecificObject Type State; busctl --system get-property org.freedesktop.NetworkManager $DEV org.freedesktop.NetworkManager.Device.Wireless ActiveAccessPoint
check "connected to CasaKx, bar shows Wi-Fi" "[ $(g net 3) = 2 ] && [ \"$(apf CasaKx 6)\" = 1 ] && [ $(g net 7) = 82 ]"
grim $OUT/t25-connected.png
grim -g "1100,672 180x48" $OUT/t25-bar-wifi.png
click $((FX+120)) $(row 0)
sleep 0.5
check "click on the connected network disconnects" "[ $(g net 3) = 0 ] && grep -q DeactivateConnection /tmp/mon.log"
# saved profile: no password
VY=$(geom | awk -F'\t' '$1=="ap"&&$3=="Vizinho"{print $2}')
click $((FX+120)) $(row $VY); sleep 0.6
check "saved network connects with ActivateConnection, no password box" "grep -q 'member=ActivateConnection' /tmp/mon.log && [ \"$(apf Vizinho 6)\" = 1 ]"
# VPN
python3 /proj/tests/fakenm.py vpn-add >/dev/null; sleep 0.6
check "VPN profile listed" "geom | grep -q $'^vpn\t0\tTrabalho VPN\t0'"
IFS=$'\t' read _ _ _ FX FY FW FH _ <<<"$(lay xde-quicksettings)"
click $((FX+200)) $((FY+FH-36)); sleep 0.6
check "VPN switch turns it on" "geom | grep -q $'^vpn\t0\tTrabalho VPN\t1'"
grim $OUT/t25-vpn.png
click $((FX+200)) $((FY+FH-36)); sleep 0.6
check "and off again" "geom | grep -q $'^vpn\t0\tTrabalho VPN\t0'"
# Wi-Fi radio switch
click $((FX+360-20-20)) $((FY+36)); sleep 0.6
check "Wi-Fi switch turns the radio off (list hidden)" "[ $(g net 4) = 0 ] && [ $(g net 5) = 0 ]"
grim $OUT/t25-wifi-off.png
for th in win11-dark dark; do echo "theme = $th" > $XDG_CONFIG_HOME/xplora-de/xde.conf; sleep 0.4; grim $OUT/t25-$th.png; done
IFS=$'\t' read _ _ _ FX FY FW FH _ <<<"$(lay xde-quicksettings)"
click $((FX+360-20-20)) $((FY+36)); sleep 0.6
check "and back on" "[ $(g net 4) = 1 ] && [ $(g net 5) = 3 ]"
grim $OUT/t25-dark-list.png
wtype -k Escape; sleep 0.3
BP=$(pgrep -x xde-bar)
kill $NMP; sleep 0.8
check "NM gone: bar survives and hides the network" "kill -0 $BP && [ $(g net 2) = 0 ]"
python3 -m dbusmock --system --template networkmanager >/tmp/nm.log 2>&1 & NMP=$!
sleep 1; python3 /proj/tests/fakenm.py setup >/dev/null; sleep 0.8
check "NM back: picked up again" "[ $(g net 2) = 1 ] && [ $(g net 5) = 3 ]"
check "bar still 1 thread" "[ $(ls /proc/$BP/task | wc -l) = 1 ]"
sleep 1; T0=$(awk '{print $14+$15}' /proc/$BP/stat); sleep 3; T1=$(awk '{print $14+$15}' /proc/$BP/stat)
check "bar idle 0 ticks with NM connected" "[ $T0 = $T1 ]"
summary

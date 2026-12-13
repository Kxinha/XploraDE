# 6.3 Network page: Wi-Fi properties, known networks (auto connect, IP settings with IPv6, forget),
# hidden network and mobile hotspot requests, against the dbusmock NetworkManager.
source /proj/tests/lib.sh
eval $(dbus-daemon --session --fork --print-address=1 | sed 's/^/export DBUS_SESSION_BUS_ADDRESS=/')
export DBUS_SYSTEM_BUS_ADDRESS=$(dbus-daemon --session --fork --print-address=1)
python3 -m dbusmock --system --template networkmanager >/tmp/nm.log 2>&1 &
for i in $(seq 50); do busctl --system status org.freedesktop.NetworkManager >/dev/null 2>&1 && break; sleep 0.1; done
DEV=$(python3 /proj/tests/fakenm.py setup)
python3 /proj/tests/fakenm.py ethernet >/dev/null
python3 /proj/tests/fakenm.py vpn-add >/dev/null
python3 /proj/tests/fakenm.py wifi-up $DEV >/dev/null
NMS(){ python3 /proj/tests/fakenm.py settings; }
xde_start
for i in $(seq 50); do dump | grep -q "^layer.xde-bar" && break; sleep 0.1; done
export XDE_SETTINGS_HITS=/tmp/hits
UB=$(dump | awk -F'\t' '$1=="usable"{print $4+$6; exit}')   # bottom of the free area (above the taskbar)
f(){ IFS=$'\t' read _ _ X Y W H _ <<<"$(win Settings)"; }
# click the hit area with this id, scrolling until it is on screen
hitc(){ local id=$1 n hx hy hw hh
  for n in $(seq 40); do
    read hx hy hw hh < <(awk -v i=$id '$1==i{print $2,$3,$4,$5; exit}' /tmp/hits)
    [ -z "$hx" ] && { echo "no hit $id"; return 1; }
    if [ $hy -lt 90 ]; then ctl cursor $((X + 600)) $((Y + 300)); ctl scroll -40; sleep 0.25; continue; fi
    if [ $((Y + 32 + hy + hh)) -gt $((UB - 4)) ]; then ctl cursor $((X + 600)) $((Y + 300)); ctl scroll 40; sleep 0.25; continue; fi
    ctl cursor $((X + hx + hw / 2)) $((Y + 32 + hy + hh / 2)); ctl press 0; ctl release 0; sleep 0.5; return 0
  done; return 1; }
/proj/build/xde-settings network >/tmp/set.log 2>&1 &
check "Settings opens on Network" "wait_win Settings"
sleep 1; f
grim $OUT/t63-net.png
check "Wi-Fi properties drawn (wifi connected)" "grep -q . /tmp/hits && [ -s $OUT/t63-net.png ]"
# known networks ids: AUTO 1500+i, IP 1570+i, FORGET 1640+i, in NM ListConnections order
NMS > /tmp/s0
VIZ=$(awk -F'|' '$1=="Vizinho"{print NR-1}' /tmp/s0); ETH=$(awk -F'|' '$2=="802-3-ethernet"{print NR-1}' /tmp/s0)
check "known networks list every profile (Wi-Fi, Ethernet, VPN)" "[ \$(wc -l < /tmp/s0) -ge 3 ] && grep -q '^165[0-9] \|^164[0-9] ' /tmp/hits && [ \$(grep -c '^16[4-9][0-9] ' /tmp/hits) -ge 3 ]"
hitc $((1500 + VIZ))
for i in $(seq 20); do NMS | grep -q '^Vizinho|802-11-wireless|False' && break; sleep 0.1; done
check "Auto connect toggle writes connection.autoconnect = false" "NMS | grep -q '^Vizinho|802-11-wireless|False'"
hitc $((1570 + VIZ)); sleep 0.3
grim $OUT/t63-ipedit.png
hitc 932      # Manual pill (H_IP_MAN)
hitc 900; wtype "192.168.1.50"
hitc 901; for i in 1 2 3; do wtype -k BackSpace; done; wtype "24"
hitc 902; wtype "192.168.1.1"
hitc 903; wtype "9.9.9.9"
hitc 1490     # IPv6 off
grim $OUT/t63-ipedit2.png
hitc 933      # Save
sleep 0.6; NMS > /tmp/s1; cat /tmp/s1
check "Wi-Fi profile saved manual IPv4 + IPv6 disabled" "grep -q '^Vizinho|802-11-wireless|False|manual|192.168.1.50/24|192.168.1.1|disabled' /tmp/s1"
hitc 1480    # Hidden network: Add
wtype "Oculta"; wtype -k Tab; wtype "segredo123"; grim $OUT/t63-hidden.png; wtype -k Return; sleep 0.6
check "hidden network asks NM with hidden=true and the key" "grep -q 'AddAndActivateConnection' /tmp/nm.log && grep 'AddAndActivateConnection' /tmp/nm.log | grep -q 'Oculta' && grep 'AddAndActivateConnection' /tmp/nm.log | grep -q 'hidden'"
check "the typed key is never drawn" "! grep -q segredo /tmp/set.log"
hitc 1485; sleep 0.6   # hotspot on with the generated name/password
check "hotspot asks NM for an AP profile with shared IPv4" "grep 'AddAndActivateConnection' /tmp/nm.log | grep -q '\"mode\": \"ap\"' && grep 'AddAndActivateConnection' /tmp/nm.log | grep -q 'shared'"
grim $OUT/t63-hotspot.png; grep AddAndActivate /tmp/nm.log | tail -2 | cut -c1-400
hitc $((1640 + ETH)); sleep 0.6
check "Forget deletes the Ethernet profile" "! NMS | grep -q '|802-3-ethernet|'"
summary

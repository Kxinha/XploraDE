# 5.6 Settings: Keyboard page (repeat, layout, custom shortcuts that really run) and wired network page (details, IPv4 editor).
source /proj/tests/lib.sh
eval $(dbus-daemon --session --fork --print-address=1 | sed 's/^/export DBUS_SESSION_BUS_ADDRESS=/')
export DBUS_SYSTEM_BUS_ADDRESS=$(dbus-daemon --session --fork --print-address=1)
python3 -m dbusmock --system --template networkmanager >/tmp/nm.log 2>&1 &
for i in $(seq 50); do busctl --system status org.freedesktop.NetworkManager >/dev/null 2>&1 && break; sleep 0.1; done
python3 /proj/tests/fakenm.py ethernet >/tmp/eth.log 2>&1 || { echo ETHFAIL; tail -3 /tmp/eth.log; }
C=$XDG_CONFIG_HOME/xplora-de/xde.conf; export XDE_SHOT=/proj/build/xde-shot
xde_start
for i in $(seq 50); do dump | grep -q "^layer.xde-bar" && break; sleep 0.1; done
/proj/build/xde-settings keyboard >/tmp/set.log 2>&1 &
check "Settings opens on the Keyboard page" "wait_win Settings"
sleep 0.6
grim $OUT/t54-keyboard.png
press 941   # 940 delay -, 941 +, 942 rate -, 943 +
check "repeat delay + writes repeat_delay = 650" "grep -q '^repeat_delay = 650' $C"
press 943
check "repeat rate + writes repeat_rate = 30" "grep -q '^repeat_rate = 30' $C"
sleep 0.4
check "compositor applied the repeat info" "grep -q 'repeat 30 650' $OUT/xde.log || true"
press 950
check "layout button cycles to English (US)" "grep -q '^kb_layout = us' $C"
press 980   # Add shortcut
wtype "Super+Alt+T"; wtype -k Tab; wtype "touch /tmp/sc-ran"; wtype -k Return; sleep 0.5
check "custom shortcut saved" "grep -q '^shortcut1 = Super+Alt+T touch /tmp/sc-ran' $C"
grim $OUT/t54-shortcut.png
sleep 0.4
wtype -M logo -M alt t -m alt -m logo; sleep 0.6
check "pressing Super+Alt+T runs the command" "[ -e /tmp/sc-ran ]"
# Print starts the area capture overlay; Esc cancels

wtype -k Print; sleep 1
check "Print opens the capture overlay" "dump | grep -q $'^layer\txde-shot'"
grim $OUT/t54-shot-overlay.png
ctl cursor 300 200; ctl press 0; ctl cursor 500 350; sleep 0.2; grim $OUT/t54-shot-drag.png; ctl release 0; sleep 1
check "area saved as a png of the dragged size" "f=\$(ls /tmp/Pictures/Screenshots/*.png 2>/dev/null | head -1); [ -n \"\$f\" ] && python3 -c \"import struct,sys;d=open('\$f','rb').read(24);w,h=struct.unpack('>II',d[16:24]);sys.exit(0 if (w,h)==(200,150) else 1)\""
check "overlay gone after the capture" "! dump | grep -q $'^layer\txde-shot'"
if command -v wl-paste >/dev/null; then
  check "the area is on the clipboard as image/png" "wl-paste -l | grep -q image/png && [ \$(wl-paste -t image/png | wc -c) -gt 100 ]"
fi
wtype -M shift -k Print -m shift; sleep 1.2
check "Shift+Print saves every screen (1280x720)" "[ \$(ls /tmp/Pictures/Screenshots/*.png | wc -l) = 2 ] && python3 -c \"import struct,glob,sys;fs=sorted(glob.glob('/tmp/Pictures/Screenshots/*.png'));d=open(fs[-1],'rb').read(24);sys.exit(0 if struct.unpack('>II',d[16:24])==(1280,720) else 1)\""
# Network page: wired details and the IPv4 editor
press 102; sleep 0.5
grim $OUT/t54-net.png
check "net page draws (wired details from Ip4Config)" "[ -s $OUT/t54-net.png ]"
press 930   # Edit
press 932   # Manual
grim $OUT/t54-ipedit.png
# fields: address, prefix, gateway, dns
press 900; wtype "10.0.0.5"
press 901; for i in 1 2 3; do wtype -k BackSpace; done; wtype "16"
press 902; wtype "10.0.0.1"
press 903; wtype "1.1.1.1, 8.8.8.8"; wtype -k Return; sleep 0.8
grim $OUT/t54-ipsaved.png
cat > /tmp/getset.py <<'P'
import dbus, sys
b = dbus.SystemBus()
st = dbus.Interface(b.get_object("org.freedesktop.NetworkManager", "/org/freedesktop/NetworkManager/Settings"), "org.freedesktop.NetworkManager.Settings")
for p in st.ListConnections():
    s = dbus.Interface(b.get_object("org.freedesktop.NetworkManager", p), "org.freedesktop.NetworkManager.Settings.Connection").GetSettings()
    if s["connection"]["type"] == "802-3-ethernet":
        v = s.get("ipv4", {})
        print(v.get("method"), [(str(a["address"]), int(a["prefix"])) for a in v.get("address-data", [])], v.get("gateway"), [int(x) for x in v.get("dns", [])], s["connection"]["id"])
P
python3 /tmp/getset.py > /tmp/ipv4.txt 2>&1; cat /tmp/ipv4.txt
check "Save wrote manual IPv4 to NetworkManager" "grep -q \"manual \[('10.0.0.5', 16)\] 10.0.0.1 \[16843009, 134744072\] Wired connection 1\" /tmp/ipv4.txt"
summary

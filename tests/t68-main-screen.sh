# Bugs from real use: games on the wrong screen, Steam's minimize, X11 icons, doubled tray icons, dialogs.
source /proj/tests/lib.sh
eval $(dbus-daemon --session --fork --print-address=1 | sed 's/^/export DBUS_SESSION_BUS_ADDRESS=/')
export XDE_XWAYLAND_NOGL=/proj/data/xwayland/xde-xwayland-nogl XDE_HEADLESS_OUTPUTS=2
echo "primary = HEADLESS-2" >> $XDG_CONFIG_HOME/xplora-de/xde.conf
XW=/proj/build/xde-xwin
xde_start
for i in $(seq 50); do dump | grep -q "^layer.xde-bar" && break; sleep 0.1; done; sleep 0.5
export DISPLAY=$(tr "\0" "\n" </proc/$(pgrep -x xde-bar)/environ | sed -n 's/^DISPLAY=//p')
f(){ IFS=$'\t' read _ _ X Y W H FOC _ MAX MIN _ <<<"$(win "$1")"; }
fs_on(){ dump | grep -q "^game.$1.$2"; }
ctl cursor 300 300
foot -o key-bindings.fullscreen=F11 -T NATIVE sleep 90 & wait_win NATIVE; f NATIVE
check "new window opens on the chosen main screen, mouse on the other ($X)" "[ $X -ge 1280 ]"
$XW game1 GAMEFS fs & P=$!; wait_win GAMEFS; sleep 0.4
check "X game asking fullscreen lands on the main screen" "fs_on HEADLESS-2 GAMEFS && ! fs_on HEADLESS-1 GAMEFS"
kill $P; sleep 0.4
$XW game2 GAMEBL noborder size 1280x720 pos 0,0 & P=$!; wait_win GAMEBL; sleep 0.4
check "borderless game the size of a screen too" "fs_on HEADLESS-2 GAMEBL"
kill $P; sleep 0.4
/proj/build/xde-gameclient --title WLGAME --seconds 60 >/dev/null 2>&1 & P=$!; wait_win WLGAME; sleep 0.4
check "Wayland game too" "fs_on HEADLESS-2 WLGAME"
kill $P; sleep 0.4
# a video the user dragged to the side screen goes fullscreen there
carry NATIVE 500 300
f NATIVE; ctl focus NATIVE; ctl key 87; sleep 0.5
check "window dragged to the side screen ($X) goes fullscreen there" "[ $X -lt 1280 ] && fs_on HEADLESS-1 NATIVE"
ctl key 87; sleep 0.3
# minimize asked by the app, icon, dialog
$XW steamlike STEAM noborder icon size 500x400 pos 50,50 iconify 1200 & P=$!; wait_win STEAM; sleep 0.3
f STEAM; check "before: STEAM visible" "[ $MIN = 0 ]"
grim -o HEADLESS-2 $OUT/t68-icon.png
sleep 1.6; f STEAM; check "the app's own minimize button works" "[ $MIN = 1 ]"
ctl restore STEAM; f STEAM; check "and it comes back" "[ $MIN = 0 ] && [ $FOC = 1 ]"
check "X11 icon saved for the taskbar" "[ -s $XDG_RUNTIME_DIR/xde-icons/steamlike.png ]"
RED=$(python3 - $OUT/t68-icon.png <<'P'
import sys,zlib,struct
d=open(sys.argv[1],'rb').read(); p=8; z=b''
while p<len(d):
    n,t=struct.unpack('>I4s',d[p:p+8])
    if t==b'IHDR': w,h,b,c=struct.unpack('>IIBB',d[p+8:p+18])
    if t==b'IDAT': z+=d[p+8:p+8+n]
    p+=12+n
r=zlib.decompress(z); bpp=4 if c==6 else 3; st=w*bpp; prev=bytearray(st); o=0; k=0
for row in range(h):
    f=r[o]; l=bytearray(r[o+1:o+1+st]); o+=1+st
    for i in range(st):
        a=l[i-bpp] if i>=bpp else 0; u=prev[i]; q=prev[i-bpp] if i>=bpp else 0
        if f==1: l[i]=(l[i]+a)&255
        elif f==2: l[i]=(l[i]+u)&255
        elif f==3: l[i]=(l[i]+(a+u)//2)&255
        elif f==4:
            e=a+u-q; A,B,C=abs(e-a),abs(e-u),abs(e-q); l[i]=(l[i]+(a if A<=B and A<=C else u if B<=C else q))&255
    prev=l
    if row>=672: k+=sum(1 for x in range(w) if l[x*bpp]>240 and l[x*bpp+1]<15 and l[x*bpp+2]<15)
print(k)
P
)
check "taskbar draws the window's own icon ($RED red pixels)" "[ $RED -gt 150 ]"
kill $P
$XW app APP size 600x400 dialog & P=$!; wait_win "APP dialog"; f APP; AX=$((X+W/2)); AY=$((Y+H/2)); f "APP dialog"
check "dialog centered over its window ($AX,$AY $((X+W/2)),$((Y+H/2)))" "[ $((X+W/2-AX)) -le 20 ] && [ $((AX-X-W/2)) -le 20 ] && [ $((Y+H/2-AY)) -le 40 ] && [ $((AY-Y-H/2)) -le 40 ]"
kill $P
# tray: Electron registers the same icon twice
g(){ echo "geom /tmp/geom" > $XDG_RUNTIME_DIR/xde-bar.ctl; sleep 0.25; grep -c $'^ti\t.*\telectron\t' /tmp/geom; }
reg(){ busctl --user get-property org.kde.StatusNotifierWatcher /StatusNotifierWatcher org.kde.StatusNotifierWatcher RegisteredStatusNotifierItems; }
T0=$(g); /proj/build/xde-sni electron & P=$!; sleep 1; reg
check "one tray icon, not two ($T0 -> $(g))" "[ $(g) = $((T0+1)) ]"
kill $P; sleep 0.5; check "gone when the app quits" "[ $(g) = $T0 ]"
summary

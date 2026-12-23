# The mouse pointer: not in screenshots when it is painted in software, and never left
# behind with the shape of the last window border.
source /proj/tests/lib.sh
export WLR_NO_HARDWARE_CURSORS=1 XDE_HEADLESS_OUTPUTS=2 XDE_HEADLESS_COPY=HEADLESS-2 HOME=/tmp
mkdir -p $XDG_CONFIG_HOME/xplora-de; echo 'wallpaper =' > $XDG_CONFIG_HOME/xplora-de/xde.conf
xde_start
for i in $(seq 50); do [ "$(dump | grep -c $'^layer\txde-bar')" = 2 ] && break; sleep 0.1; done; sleep 0.5
# is there anything but the flat desktop color in the 60 px around X Y of a picture?
cat > /tmp/spot.py <<'P'
import sys; sys.path.insert(0, '/proj/tests/tools')
from px import load
w, h, bpp, rows = load(sys.argv[1]); x, y = int(sys.argv[2]), int(sys.argv[3])
seen = {bytes(rows[j][i*bpp:i*bpp+3]) for j in range(y-30, y+30) for i in range(x-30, x+30)}
print(len(seen))
P
spot_colors(){ python3 /tmp/spot.py "$1" $2 $3; }
last(){ ls -t /tmp/Pictures/Screenshots/*.png | head -1; }
shot(){ timeout 10 /proj/build/xde-shot -f >/tmp/o1 2>&1 & sleep 1.5; pkill -x xde-shot; wait $! 2>/dev/null; }
ctl cursor 900 300; sleep 0.3
grim -c $OUT/t79-with.png
check "the pointer really is painted in software here" "[ $(spot_colors $OUT/t79-with.png 900 300) -gt 1 ]"
sleep 0.6; grim $OUT/t79-without.png
check "a screenshot without pointer has none" "[ $(spot_colors $OUT/t79-without.png 900 300) = 1 ]"
shot; check "xde-shot: none on a normal screen" "[ $(spot_colors "$(last)" 900 300) = 1 ]"
ctl cursor 2100 300; sleep 0.5
rm -f /tmp/Pictures/Screenshots/*; XDE_SHOT_TEST_SOCKET=HEADLESS-2 shot
check "xde-shot: none on a screen of the second graphics card" "[ $(spot_colors "$(last)" 2100 300) = 1 ]"
sleep 0.6; grim -c $OUT/t79-back.png
check "the pointer is back on the screen after it" "[ $(spot_colors $OUT/t79-back.png 2100 300) -gt 1 ]"
# a recorder that takes every frame must not make the pointer vanish
sleep 0.6; for i in 1 2 3 4 5 6; do grim /tmp/r$i.png; done
check "many captures in a row: only the first one hides it" "[ $(spot_colors /tmp/r1.png 2100 300) = 1 ] && [ $(spot_colors /tmp/r6.png 2100 300) -gt 1 ]"

# --- shape: over Settings, coming from its left border
/proj/build/xde-settings mouse >/dev/null 2>&1 & wait_win Settings; sleep 0.6
IFS=$'\t' read _ _ X Y W H _ <<<"$(win Settings)"
P(){ dump | awk -F'\t' '$1=="pointer"{print $2}'; }
ctl cursor $((X-3)) $((Y+200)); check "border: resize arrows on the first move ($(P))" "[ $(P) = w-resize ]"
ctl cursor $((X+100)) $((Y+200)); check "inside: plain arrow ($(P))" "[ $(P) = default ]"
ctl cursor $((X+W+3)) $((Y+200)); ctl press 0; ctl cursor $((X+W+40)) $((Y+200)); ctl release 0
ctl cursor $((X+W-100)) $((Y+200)); check "after a resize too ($(P))" "[ $(P) = default ]"
pkill -x xde-settings; sleep 0.3

# --- a program through Xwayland that picks no cursor (Minecraft and other GLFW games)
export XDE_XWAYLAND_NOGL=/proj/data/xwayland/xde-xwayland-nogl DISPLAY=$(tr "\0" "\n" </proc/$(pgrep -x xde-bar)/environ | sed -n 's/^DISPLAY=//p')
# the box of the pointer around its tip at X Y (left top right bottom): a picture with
# it against one without. The box, because the pixels in the shadow depend on what is below
arrow(){ sleep 0.7; grim /tmp/n.png; grim -c /tmp/c.png; cp /tmp/c.png $OUT/t79-$3.png; python3 - $1 $2 <<'P'
import sys; sys.path.insert(0, '/proj/tests/tools')
from px import load
a, b = load('/tmp/n.png'), load('/tmp/c.png'); x, y, B = int(sys.argv[1]), int(sys.argv[2]), a[2]
d = [(i-x, j-y) for j in range(y-30, y+60) for i in range(x-30, x+60)
     if sum(abs(p-q) for p, q in zip(a[3][j][i*B:i*B+3], b[3][j][i*B:i*B+3])) > 90]
print(*((min(i for i, _ in d), min(j for _, j in d), max(i for i, _ in d), max(j for _, j in d)) if d else (0, 0, 0, 0)))
P
}
ctl cursor 100 600; D=$(arrow 100 600 desktop)
/proj/build/xde-xwin plain PLAIN size 400x300 >/dev/null 2>&1 & XP=$!; wait_win PLAIN; sleep 0.5
IFS=$'\t' read _ _ X Y _ <<<"$(win PLAIN)"; ctl cursor $((X+200)) $((Y+150)); ctl move 2 2
A=$(arrow $((X+202)) $((Y+152)) xwayland)
same(){ python3 -c "a=[int(v) for v in '$1'.split()]; b=[int(v)*$3 for v in '$2'.split()]; exit(not (b[3]-b[1] > 12*$3 and all(abs(p-q) <= 2*$3 for p, q in zip(a, b))))"; }
check "X window without a cursor: the same arrow as everywhere ($A, desktop $D)" "same '$A' '$D' 1"
kill $XP; sleep 0.3
echo 'cursor_size = 48' >> $XDG_CONFIG_HOME/xplora-de/xde.conf; sleep 0.6
/proj/build/xde-xwin plain PLAIN size 400x300 >/dev/null 2>&1 & XP=$!; wait_win PLAIN; sleep 0.5
IFS=$'\t' read _ _ X Y _ <<<"$(win PLAIN)"; ctl cursor $((X+200)) $((Y+150)); ctl move 2 2
A2=$(arrow $((X+202)) $((Y+152)) xwayland48)
check "and it follows the size picked in Settings ($A2)" "same '$A2' '$D' 2"
kill $XP
summary

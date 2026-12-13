# Clipboard history (Super+V): texts and PNG images are kept, picking one pastes it
# into the focused window, pin/delete/clear, off switch, kept across restarts.
source /proj/tests/lib.sh
eval $(dbus-daemon --session --fork --print-address=1 | sed 's/^/export DBUS_SESSION_BUS_ADDRESS=/')
export XDE_NO_DESKTOP=1
C=$XDG_CONFIG_HOME/xplora-de/xde.conf
xde_start
for i in $(seq 50); do dump | grep -q $'^layer\txde-bar' && break; sleep 0.1; done
sleep 0.5
geom(){ echo "geom /tmp/geom" > $XDG_RUNTIME_DIR/xde-bar.ctl; sleep 0.25; cat /tmp/geom; }
g(){ geom | awk -F'\t' -v k=$1 -v c=$2 '$1==k{print $c}'; }
item(){ geom | awk -F'\t' -v i=$1 -v c=$2 '$1=="citem" && $2==i {print $c}'; }
lay(){ dump | awk -F'\t' -v key="$1" '$1=="layer" && $2==key {print $4,$5,$6,$7}'; }
check "bar has a data control device" '[ "$(g clip 5)" = 1 ]'
printf 'pasted line\n' | wl-copy; sleep 0.3
wl-copy "second text"; sleep 0.3
geom | grep -E "^c(lip|item)"
check "two texts in the history, newest first" '[ "$(g clip 3)" = 2 ] && [ "$(item 0 6)" = "second text" ] && [ "$(item 1 6)" = "pasted line" ]'
python3 - <<'PY'
import zlib, struct
w, h = 64, 32
raw = b''.join(b'\x00' + bytes([200, 40, 40, 255]) * w for _ in range(h))
def chunk(t, d): return struct.pack('>I', len(d)) + t + d + struct.pack('>I', zlib.crc32(t + d) & 0xffffffff)
open('/tmp/red.png', 'wb').write(b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 6, 0, 0, 0)) + chunk(b'IDAT', zlib.compress(raw)) + chunk(b'IEND', b''))
PY
wl-copy --type image/png < /tmp/red.png; sleep 0.4
check "PNG image kept as an image entry" '[ "$(g clip 3)" = 3 ] && [ "$(item 0 3)" = 1 ]'
wl-copy "second text"; sleep 0.3
check "copying the same text again moves it to the top" '[ "$(g clip 3)" = 3 ] && [ "$(item 0 6)" = "second text" ]'
# paste into a terminal: foot runs cat into a file
foot -T P sh -c 'cat > /tmp/pasted' & wait_win P; sleep 0.5
wtype -M logo -k v -m logo; sleep 0.5
read X Y W H <<<"$(lay xde-clipboard)"
check "Super+V opens the history popup" '[ -n "$W" ] && [ "$W" = 380 ]'
grim $OUT/t61-popup.png
ROW=$(geom | awk -F'\t' '$1=="citem" && $6=="pasted line" {print $5}')
ctl cursor $((X + 100)) $((Y + ROW)); ctl press 0; ctl release 0; sleep 0.8
check "pick closes the popup" '[ -z "$(lay xde-clipboard)" ]'
check "picked entry is the selection again" '[ "$(wl-paste -n)" = "pasted line" ]'
for i in $(seq 20); do grep -q "pasted line" /tmp/pasted 2>/dev/null && break; sleep 0.1; done
check "and it was pasted into the focused terminal" 'grep -q "pasted line" /tmp/pasted'
check "picked entry moved to the top" '[ "$(item 0 6)" = "pasted line" ]'
# pin the image, delete one text, clear all keeps the pin
echo clip > $XDG_RUNTIME_DIR/xde-bar.ctl; sleep 0.4
read X Y W H <<<"$(lay xde-clipboard)"
IMG=$(geom | awk -F'\t' '$1=="citem" && $3==1 {print $2}')
ROW=$(item $IMG 5)
ctl cursor $((X + 380 - 62)) $((Y + ROW - $(( (132/2) - 20 )) )); ctl press 0; ctl release 0; sleep 0.3
check "pin button pins the image" '[ "$(item $IMG 4)" = 1 ]'
ROW=$(item 0 5)
ctl cursor $((X + 380 - 30)) $((Y + ROW - 12)); ctl press 0; ctl release 0; sleep 0.3
check "X deletes an entry" '[ "$(g clip 3)" = 2 ]'
read X Y W H <<<"$(lay xde-clipboard)"
ctl cursor $((X + 380 - 58)) $((Y + 26)); ctl press 0; ctl release 0; sleep 0.3
check "Clear all keeps the pinned image" '[ "$(g clip 3)" = 1 ] && [ "$(item 0 3)" = 1 ]'
grim $OUT/t61-pinned.png
wtype -k Escape; sleep 0.3
check "Escape closes the popup" '[ -z "$(lay xde-clipboard)" ]'
# kept across restarts when asked to
echo "clip_persist = 1" >> $C; sleep 0.5
wl-copy "survives restart"; sleep 0.4
ls /tmp/.local/share/xplora-de/clipboard/
check "persist writes the entries to disk" '[ -s /tmp/.local/share/xplora-de/clipboard/index ] && [ $(ls /tmp/.local/share/xplora-de/clipboard | wc -l) = 3 ]'
ctl quit; wait $XDE_PID
xde_start
for i in $(seq 50); do dump | grep -q $'^layer\txde-bar' && break; sleep 0.1; done
sleep 0.6
geom | grep -E "^c(lip|item)"
check "history restored after restart (pin kept)" '[ "$(g clip 3)" = 2 ] && [ "$(item 0 6)" = "survives restart" ] && [ "$(item 1 4)" = 1 ]'
sed -i '/^clip_persist/d' $C; echo "clip_persist = 0" >> $C; sleep 0.5
check "turning persist off removes the files" '[ ! -e /tmp/.local/share/xplora-de/clipboard/index ]'
echo "clip_history = 0" >> $C; sleep 0.5
wl-copy "not kept"; sleep 0.3
check "history off forgets and stops recording" '[ "$(g clip 3)" = 0 ] && [ "$(g clip 2)" = 0 ]'
ctl quit; wait $XDE_PID
summary

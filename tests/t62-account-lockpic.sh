# 6.2 Accounts photo, lock screen picture (lock + public copy for the greeter) and the Clipboard page.
source /proj/tests/lib.sh
export HOME=/tmp/home XDE_USERS_DIR=/tmp/pub XDE_LOCKER=/proj/build/xde-lock
mkdir -p $HOME/Pictures; mkdir -m 1777 -p $XDE_USERS_DIR
C=$XDG_CONFIG_HOME/xplora-de/xde.conf; ME=$(id -un)
PX="python3 /proj/tests/tools/px.py"
# solid test pictures (no PIL in the container)
python3 - <<'PY'
import zlib, struct
def png(path, rgb, w=320, h=200):
    raw = b''.join(b'\0' + bytes(rgb) * w for _ in range(h))
    ch = lambda t, d: struct.pack('>I', len(d)) + t + d + struct.pack('>I', zlib.crc32(t + d))
    open(path, 'wb').write(b'\x89PNG\r\n\x1a\n' + ch(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 2, 0, 0, 0))
        + ch(b'IDAT', zlib.compress(raw)) + ch(b'IEND', b''))
png('/tmp/home/Pictures/a-red.png', (200, 0, 0))
png('/tmp/home/Pictures/b-green.png', (0, 200, 0))
png('/tmp/home/blue pic.png', (0, 0, 200))
PY
eval $(dbus-launch --sh-syntax); export DBUS_SESSION_BUS_ADDRESS
python3 /proj/tests/tools/fakeportal.py 'file:///tmp/home/blue%20pic.png' /tmp/portal.log & FP=$!
xde_start
for i in $(seq 50); do dump | grep -q "^layer.xde-bar" && break; sleep 0.1; done
f(){ IFS=$'\t' read _ _ X Y W H _ <<<"$(win Settings)"; }
click(){ ctl cursor $1 $2; ctl press 0; ctl release 0; sleep 0.6; }
at(){ click $((X + $1)) $((Y + 32 + $2)); }
/proj/build/xde-settings accounts >/tmp/set.log 2>&1 &
check "Settings opens on Accounts" "wait_win Settings"
sleep 0.8; f
# Adjust your photo card: y 92 + 152, thumbs from +64
at $((320 + 76)) $((244 + 64 + 43))
check "a picture becomes ~/.face (256 px PNG)" "[ -s $HOME/.face ] && [ \"\$($PX $HOME/.face 128 128)\" = '200 0 0' ]"
check "public copy for the greeter, readable by all" "[ -s $XDE_USERS_DIR/$ME.face ] && [ \$(stat -c %a $XDE_USERS_DIR/$ME.face) = 644 ]"
grim $OUT/t62-account.png
check "nav avatar shows the photo" "[ \"\$($PX $OUT/t62-account.png $((X + 48)) $((Y + 32 + 72)))\" = '200 0 0' ]"
at $((300 + 20 + 75)) $((244 + 64 + 98 + 4 + 16))
for i in $(seq 30); do [ "$($PX $HOME/.face 128 128)" = "0 0 200" ] && break; sleep 0.1; done
check "Browse photos asks the portal and uses the answer" "grep -q 'OpenFile Choose your photo filters=1' /tmp/portal.log && [ \"\$($PX $HOME/.face 128 128)\" = '0 0 200' ]"
at $((300 + 182 + 65)) $((244 + 64 + 98 + 4 + 16))
check "Remove photo deletes ~/.face and the public copy" "[ ! -e $HOME/.face ] && [ ! -e $XDE_USERS_DIR/$ME.face ]"
at $((320 + 76)) $((244 + 64 + 43))
# Personalization: scroll to the Lock screen card
click $((X + 120)) $((Y + 32 + 124 + 3 * 40 + 20))
ctl cursor $((X + 500)) $((Y + 300)); ctl scroll 30; ctl scroll 30; ctl scroll 30; sleep 0.5
grim $OUT/t62-perso.png
python3 - $OUT/t62-perso.png $X $((Y+32)) $W $H > /tmp/lockcard <<'PY'
# find the green thumbnail (lock grid shows a-red, b-green after Same + Accent; the Background grid is above)
import sys; sys.path.insert(0, '/proj/tests/tools'); import px
w, h, bpp, rows = px.load(sys.argv[1]); X, Y, W, H = map(int, sys.argv[2:])
hits = [(y, x) for y in range(Y, min(h, Y + H - 40), 4) for x in range(X, min(w, X + W), 4)
        if tuple(rows[y][x*bpp:x*bpp+3]) == (0, 200, 0)]
print(*(max(hits)[::-1] if hits else (0, 0)))
PY
read GX GY < /tmp/lockcard
click $GX $((GY - 20))
check "Lock screen picture saved as lock_wallpaper" "grep -q '^lock_wallpaper = /tmp/home/Pictures/b-green.png' $C"
check "and published as NAME.lock for the greeter" "cmp -s $XDE_USERS_DIR/$ME.lock $HOME/Pictures/b-green.png"
# Clipboard page
click $((X + 120)) $((Y + 32 + 124 + 8 * 40 + 20))
grim $OUT/t62-clip.png
CW=$(( W - 340 < 980 ? W - 340 : 980 ))
at $((300 + CW - 40)) $((92 + 128 + 32))
check "Clipboard: Keep after restart writes clip_persist" "grep -q '^clip_persist = 1' $C"
at $((300 + CW - 40)) $((92 + 192 + 32))
check "Clipboard: items + writes clip_max 30" "grep -q '^clip_max = 30' $C"
ctl close; sleep 0.3
# lock screen with the photo and the green picture
wtype -M logo -k l -m logo
lk(){ dump | awk -F'\t' '$1=="lock"{print $2" "$3}'; }
for i in $(seq 50); do [ "$(lk)" = "1 1" ] && break; sleep 0.1; done; sleep 0.8
grim $OUT/t62-lock.png
check "lock clock view shows the lock picture (87.5%)" "[ \"\$($PX $OUT/t62-lock.png 20 20)\" = '0 175 0' ]"
wtype -k space; sleep 0.5; grim $OUT/t62-lock-signin.png
read OW OH < <(dump | awk -F'\t' '$1=="output"{print $5" "$6; exit}')
check "sign in view darker (62.5%)" "[ \"\$($PX $OUT/t62-lock-signin.png 20 20)\" = '0 125 0' ]"
check "sign in avatar is the photo" "[ \"\$($PX $OUT/t62-lock-signin.png $((${OW:-1280} / 2)) $((${OH:-720} / 2 - 80)))\" = '200 0 0' ]"
wtype 'senha123'; wtype -k Return; sleep 2
check "unlocks as before" "[ \"\$(lk)\" = '0 0' ]"
kill $FP
summary

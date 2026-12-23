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
/proj/build/xde-settings accounts >/tmp/set.log 2>&1 &
check "Settings opens on Accounts" "wait_win Settings"
sleep 0.8; f
press 1400; sleep 0.3   # first picture
check "a picture becomes ~/.face (256 px PNG)" "[ -s $HOME/.face ] && [ \"\$($PX $HOME/.face 128 128)\" = '200 0 0' ]"
check "public copy for the greeter, readable by all" "[ -s $XDE_USERS_DIR/$ME.face ] && [ \$(stat -c %a $XDE_USERS_DIR/$ME.face) = 644 ]"
grim $OUT/t62-account.png
spot 1400; check "the page shows the photo above the pictures" "[ \"\$($PX $OUT/t62-account.png $((X + 224 + 80)) $((Y + 30 + 48 + 80)))\" = '200 0 0' ]"
press 1420
for i in $(seq 30); do [ "$($PX $HOME/.face 128 128)" = "0 0 200" ] && break; sleep 0.1; done
check "Browse photos asks the portal and uses the answer" "grep -q 'OpenFile Choose your photo filters=1' /tmp/portal.log && [ \"\$($PX $HOME/.face 128 128)\" = '0 0 200' ]"
press 1421; sleep 0.3
check "Remove photo deletes ~/.face and the public copy" "[ ! -e $HOME/.face ] && [ ! -e $XDE_USERS_DIR/$ME.face ]"
press 1400; sleep 0.3
# Appearance: 1431+i = lock picture (a-red, b-green)
press 103; press 201
check "the theme is published for the sign in screen too" "[ \"\$(cat $XDE_USERS_DIR/$ME.theme)\" = 'theme = white' ] && [ \$(stat -c %a $XDE_USERS_DIR/$ME.theme) = 644 ]"
press 1432; sleep 0.3; grim $OUT/t62-perso.png
check "Lock screen picture saved as lock_wallpaper" "grep -q '^lock_wallpaper = /tmp/home/Pictures/b-green.png' $C"
check "and published as NAME.lock for the greeter" "cmp -s $XDE_USERS_DIR/$ME.lock $HOME/Pictures/b-green.png"
# Clipboard page
press 108
grim $OUT/t62-clip.png
press 1452
check "Clipboard: Keep after restart writes clip_persist" "grep -q '^clip_persist = 1' $C"
press 1454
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

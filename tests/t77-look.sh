# 5.10 the look: app icons published for the title bars, centered title, caption buttons, three
# themes on every surface, right clicks, popups the same distance from the bar.
source /proj/tests/lib.sh
A=/tmp/data/applications; mkdir -p $A /tmp/ic; export XDG_DATA_HOME=/tmp/data XDG_DATA_DIRS=/usr/share
# a plain green picture as the icon of the app
python3 - <<'PY'
import zlib, struct
w = h = 48
raw = b''.join(b'\0' + bytes((0, 200, 0)) * w for _ in range(h))
ch = lambda t, d: struct.pack('>I', len(d)) + t + d + struct.pack('>I', zlib.crc32(t + d))
open('/tmp/ic/green.png', 'wb').write(b'\x89PNG\r\n\x1a\n' + ch(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 2, 0, 0, 0)) + ch(b'IDAT', zlib.compress(raw)) + ch(b'IEND', b''))
PY
printf '[Desktop Entry]\nType=Application\nName=Green\nIcon=/tmp/ic/green.png\nExec=foot -a green\n' > $A/green.desktop
PX="python3 /proj/tests/tools/px.py"
xde_start
for i in $(seq 50); do dump | grep -q "^layer.xde-bar" && break; sleep 0.1; done
foot -T Green -a green -w 500x260 sleep 60 & wait_win Green
I=$XDG_RUNTIME_DIR/xde-icons/green.argb
for i in $(seq 30); do [ -s $I ] && break; sleep 0.1; done; sleep 0.4
check "the shell publishes the icon, 16 and 48 px" "[ \"\$(stat -c %s $I)\" = $((16*16*4 + 48*48*4)) ]"
IFS=$'\t' read _ _ X Y W H _ <<<"$(win Green)"
grim $OUT/t77-dark.png
check "the title bar shows it at the left" "[ \"\$($PX $OUT/t77-dark.png $((X+16)) $((Y+15)))\" = '0 200 0' ]"
rgb(){ python3 - $1 <<'PY'
import sys; v = dict(l.replace(' ', '').strip().split('=') for l in open('/proj/data/themes/%s.theme' % sys.argv[1]) if '=' in l and l[0] != '#')
print(*(' '.join(str(int(v[k][i:i+2], 16)) for i in (1, 3, 5)) for k in ('title_active', 'bar_bg', 'menu_bg')), sep='\n')
PY
}
for th in dark white void; do
  echo "theme = $th" > $XDG_CONFIG_HOME/xplora-de/xde.conf; sleep 0.4
  { read T; read B; read M; } < <(rgb $th)
  ctl cursor $(tile 0); ctl press 0; ctl release 0; sleep 0.4; ctl cursor 1000 300; sleep 0.2; grim $OUT/t77-$th.png
  # title bar right of the icon, bar between the tiles and the clock, menu footer between its buttons
  check "$th: title bar, taskbar and menu in the colors of the theme" "[ \"\$($PX $OUT/t77-$th.png $((X+W-100)) $((Y+15)))\" = '$T' ] && [ \"\$($PX $OUT/t77-$th.png 900 700)\" = '$B' ] && [ \"\$($PX $OUT/t77-$th.png 346 650)\" = '$M' ]"
  wtype -k Escape; sleep 0.2
done
IFS=$'\t' read _ _ _ TX TY TW TH _ <<<"$(ctl cursor $(tile 1); ctl press 1; ctl release 1; sleep 0.4; dump | grep $'^layer\txde-taskmenu')"
check "right click menu of a tile 6 px above the bar ($TX,$TY ${TW}x$TH)" "[ $((TY+TH)) = 670 ]"
ctl quit; wait $XDE_PID
check "clean exit" "[ $? = 0 ]"
summary

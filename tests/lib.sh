# Helpers sourced inside the container. Starts xde headless with a control fifo.
export XDG_RUNTIME_DIR=/tmp/xdg; mkdir -p -m 700 $XDG_RUNTIME_DIR
export WLR_BACKENDS=headless WLR_RENDERER=pixman WLR_LIBINPUT_NO_DEVICES=1
export XDE_CTL=$XDG_RUNTIME_DIR/xde.ctl
export XDE_BAR=${XDE_BAR:-/proj/build/xde-bar}
export XDE_DATA_DIR=/proj/data XDG_CONFIG_HOME=/tmp/cfg; mkdir -p $XDG_CONFIG_HOME/xplora-de
# Settings writes "id x y w h" of everything clickable here, press uses it
export XDE_SETTINGS_HITS=/tmp/hits
# Print opens the built in tool in tests, t82 is the one about Flameshot
export XDE_FLAMESHOT=
OUT=${OUT:-/proj/tests/out}; mkdir -p $OUT
PASS=0; FAIL=0
ok(){ echo "PASS $1"; PASS=$((PASS+1)); }
bad(){ echo "FAIL $1"; FAIL=$((FAIL+1)); }
check(){ if eval "$2"; then ok "$1"; else bad "$1"; fi; }
xde_start(){
  rm -f $XDG_RUNTIME_DIR/wayland-0 $XDG_RUNTIME_DIR/wayland-0.lock
  /proj/build/xde >$OUT/xde.log 2>&1 & XDE_PID=$!
  for i in $(seq 50); do [ -S $XDG_RUNTIME_DIR/wayland-0 ] && break; sleep 0.1; done
  export WAYLAND_DISPLAY=wayland-0
}
ctl(){ echo "$*" > $XDE_CTL; sleep 0.15; }
dump(){ ctl dump /tmp/state; cat /tmp/state; }
win(){ dump | awk -F'\t' -v t="$1" '$1=="win"&&$2==t'; }
wait_win(){ for i in $(seq 60); do [ -n "$(win "$1")" ] && return 0; sleep 0.1; done; return 1; }
# carry TITLE X Y: Super+drag a window so the grabbed point lands at X,Y (new windows open on the main screen)
carry(){ local x y; ctl focus "$1"; IFS=$'\t' read _ _ x y _ <<<"$(win "$1")"; ctl alt 1; ctl cursor $((x+150)) $((y+100)); ctl press 0; ctl cursor $2 $3; ctl release 0; ctl alt 0; }
# taskbar: 40 px tiles every 44 px from the left edge, the menu button is tile 0
tile(){ echo $((28 + $1 * 44)) 696; }
# press ID: scrolls to that control of Settings and clicks the middle of it (spot: only the place, in SX SY)
spot(){
  local x y w h hx hy hw hh i
  for i in $(seq 12); do
    IFS=$'\t' read _ _ x y w h _ <<<"$(win Settings)"
    read _ hx hy hw hh <<<"$(grep "^$1 " $XDE_SETTINGS_HITS)"
    [ -n "$hw" ] || { echo "no control $1"; return 1; }
    SX=$((x + hx + hw / 2)); SY=$((y + 30 + hy + hh / 2))
    if [ $hx -gt 224 ] && [ $((hy + hh)) -gt $((h - 4)) ]; then ctl cursor $((x + w - 60)) $((y + 200)); ctl scroll 40
    elif [ $hx -gt 224 ] && [ $hy -lt 48 ]; then ctl cursor $((x + w - 60)) $((y + 200)); ctl scroll -40
    else return 0; fi
    sleep 0.25
  done
  echo "control $1 out of reach"; return 1
}
press(){ spot $1 || return 1; ctl cursor $SX $SY; ctl press 0; ctl release 0; sleep 0.4; }
summary(){ echo "RESULT pass=$PASS fail=$FAIL"; [ $FAIL = 0 ]; }

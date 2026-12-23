# Portrait screen: halves are top and bottom, like Windows 11.
source /proj/tests/lib.sh
export XDE_HEADLESS_SIZE=720x1280
xde_start
foot -T P -w 300x300 sleep 60 & wait_win P; sleep 0.5
f(){ IFS=$'\t' read _ _ X Y W H _ _ MAX MIN _ SNAP _ <<<"$(win P)"; }
key(){ wtype -M logo -k $1 -m logo; sleep 0.35; f; }
key Up; check "Win+Up: top half ($X,$Y ${W}x$H snap $SNAP)" "[ $SNAP = 10 ] && [ $X = 0 ] && [ $Y = 0 ] && [ $W = 720 ] && [ $((H+32)) = 616 ]"
key Down; key Down; check "then the bottom half ($X,$Y ${W}x$H snap $SNAP)" "[ $SNAP = 11 ] && [ $X = 0 ] && [ $Y = 616 ] && [ $W = 720 ]"
summary

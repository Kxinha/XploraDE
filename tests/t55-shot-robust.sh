# 5.7 xde-shot on real hardware: a linear copy output (second GPU) is read through the
# compositor socket, a stuck older xde-shot is replaced, nothing waits forever.
source /proj/tests/lib.sh
export XDE_HEADLESS_OUTPUTS=2 XDE_HEADLESS_COPY=HEADLESS-2 XDE_SHOT=/proj/build/xde-shot HOME=/tmp
xde_start; sleep 1.5
check "compositor socket exists" "[ -S $XDG_RUNTIME_DIR/xde-shot-wayland-0.sock ]"
ctl cursor 1600 300; foot -T B -w 600x400 sleep 60 & wait_win B; carry B 1750 300; sleep 0.5
XDE_SHOT_TEST_SOCKET=HEADLESS-2 timeout 10 /proj/build/xde-shot -f >/tmp/o1 2>&1 & S1=$!; sleep 2
check "-f returns a file" "grep -q 'Screenshot' /tmp/o1"
f=$(ls /tmp/Pictures/Screenshots/*.png | head -1)
check "both monitors in the -f shot (2560x720)" "python3 -c \"import struct,sys;d=open('$f','rb').read(24);sys.exit(0 if struct.unpack('>II',d[16:24])==(2560,720) else 1)\""
check "copy output pixels come from the compositor (terminal at 1800,300 is dark)" "[ \$(python3 /proj/tests/tools/px.py \"$f\" 1800 300 | awk '{print (\$1<80)}') = 1 ]"
check "copy output background is the wallpaper, not black (2400,600)" "[ \$(python3 /proj/tests/tools/px.py \"$f\" 2400 600 | awk '{print (\$1>150)}') = 1 ]"
# second instance replaces the first (which still owns the clipboard)
/proj/build/xde-shot & S2=$!; sleep 1.5
check "new Print kills the old xde-shot" "! kill -0 $S1 2>/dev/null"
check "overlay on both monitors" "[ \$(dump | grep -c $'^layer\txde-shot') = 2 ]"
ctl key Escape 2>/dev/null; kill $S2 2>/dev/null
summary

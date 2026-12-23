# Drag and drop between two apps: icon, enter/leave/motion on the target, data, cancel.
source /proj/tests/lib.sh
C=/proj/build/xde-inputclient
xde_start
$C dragsrc SRC >$OUT/src.log & wait_win SRC
$C dragdst DST >$OUT/dst.log & DP=$!; wait_win DST
pos(){ IFS=$'\t' read _ _ X Y _ <<<"$(win $1)"; }
# the two windows overlap (cascade): use the strip of each that stays visible
pos SRC; SX=$((X+16)); SY=$((Y+100)); pos DST; DX=$((X+280)); DY=$((Y+60))
echo "src $SX,$SY dst $DX,$DY"
ctl focus SRC
ctl cursor $SX $SY; ctl press 0
check "source asked for the drag" "grep -q 'drag started' $OUT/src.log"
: >$OUT/dst.log
ctl move $((DX-SX)) $((DY-SY)); ctl move 5 5
grep -m4 dnd $OUT/dst.log
check "target got the drag with the offered text" "grep -q 'offer text/plain' $OUT/dst.log && grep -q dnd-enter $OUT/dst.log"
check "target follows the mouse" "grep -q 'dnd-motion 285 65' $OUT/dst.log"
check "no normal pointer events for the target while dragging" "! grep -q ^enter $OUT/dst.log"
grim $OUT/t65-drag.png
red(){ python3 - "$1" "$2" "$3" <<'P'
import sys,zlib,struct
d=open(sys.argv[1],'rb').read(); x,y=int(sys.argv[2]),int(sys.argv[3]); p=8; z=b''
while p<len(d):
    n,t=struct.unpack('>I4s',d[p:p+8])
    if t==b'IHDR': w,h,b,c=struct.unpack('>IIBB',d[p+8:p+18])
    if t==b'IDAT': z+=d[p+8:p+8+n]
    p+=12+n
r=zlib.decompress(z); bpp=4 if c==6 else 3; st=w*bpp; prev=bytearray(st); o=0
for row in range(y+1):
    f=r[o]; l=bytearray(r[o+1:o+1+st]); o+=1+st
    for i in range(st):
        a=l[i-bpp] if i>=bpp else 0; u=prev[i]; q=prev[i-bpp] if i>=bpp else 0
        if f==1: l[i]=(l[i]+a)&255
        elif f==2: l[i]=(l[i]+u)&255
        elif f==3: l[i]=(l[i]+(a+u)//2)&255
        elif f==4:
            e=a+u-q; A,B,C=abs(e-a),abs(e-u),abs(e-q); l[i]=(l[i]+(a if A<=B and A<=C else u if B<=C else q))&255
    prev=l
print(*prev[x*bpp:x*bpp+3])
P
}
RGB=$(red $OUT/t65-drag.png $((DX+5+30)) $((DY+5+30))); echo "pixel under the icon: $RGB"
check "the drag icon is drawn at the mouse" "[ '$RGB' = '255 0 0' ]"
ctl release 0; sleep 0.3
check "target received the data" "grep -q 'dropped hello drag' $OUT/dst.log"
check "source was told it finished" "grep -q finished $OUT/src.log"
check "pointer goes back to the window under it" "grep -q '^enter 285 65' $OUT/dst.log"
grim $OUT/t65-after.png
RGB=$(red $OUT/t65-after.png $((DX+5+30)) $((DY+5+30)))
check "icon gone after the drop ($RGB)" "[ '$RGB' != '255 0 0' ]"
# drop on nothing: cancelled
: >$OUT/src.log; ctl focus SRC; ctl cursor $SX $SY; ctl press 0; ctl cursor 1200 600; ctl release 0; sleep 0.2
check "drop on nobody is cancelled" "grep -q cancelled $OUT/src.log"
# Escape cancels
: >$OUT/src.log; ctl cursor $SX $SY; ctl press 0; ctl cursor 1200 600; wtype -k Escape; sleep 0.2
check "Escape cancels the drag" "grep -q cancelled $OUT/src.log"
ctl release 0
# target dies in the middle
: >$OUT/src.log; ctl focus SRC; ctl cursor $SX $SY; ctl press 0; ctl move $((DX-SX)) $((DY-SY)); kill -9 $DP; sleep 0.3; ctl release 0; sleep 0.2
check "target dying mid drag is harmless" "kill -0 $XDE_PID && grep -q cancelled $OUT/src.log"
# source dies in the middle
ctl cursor $SX $SY; ctl press 0; ctl cursor 1200 600; pkill -9 -f 'xde-inputclient dragsrc'; sleep 0.3; ctl release 0
foot -T F sleep 30 & wait_win F
check "source dying mid drag is harmless" "kill -0 $XDE_PID && [ -n \"$(win F)\" ]"
# the lock screen ends a drag too
: >$OUT/src.log; $C dragsrc S2 >$OUT/src.log & wait_win S2; pos S2; ctl focus S2; ctl cursor $((X+16)) $((Y+100)); ctl press 0; ctl cursor 1200 600; /proj/build/xde-lock >/dev/null 2>&1 & sleep 1.2; LP=$(pgrep -x xde-lock)
wait_lock(){ dump | grep -q $'^lock\t1'; }
check "lock screen cancels the drag" "wait_lock && grep -q cancelled $OUT/src.log"
ctl release 0
summary

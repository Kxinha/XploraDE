# 3.4 games: real fullscreen, tearing via wp_tearing_control_v1, VRR with fallback.
source /proj/tests/lib.sh
G=/proj/build/xde-gameclient
export XDE_LOCKER=/proj/build/xde-lock
xde_start
for i in $(seq 50); do dump | grep -q "^layer.xde-bar" && break; sleep 0.1; done
gm(){ dump | awk -F'\t' '$1=="game"&&$2=="HEADLESS-1"'; }
gf(){ gm | cut -f$1; }   # 3 title 4 hint 5 tearing_now 6 frames 7 rejected 8 vrr 9 vrr_failed
OB=$(dump | awk -F'\t' '$1=="output"&&$2=="HEADLESS-1"{print $3" "$4" "$5" "$6}')
foot -T Editor sh -c 'sleep 60' & wait_win Editor
$G --title Jogo 2>$OUT/game1.log & GP=$!
wait_win Jogo; sleep 1
W=$(win Jogo | cut -f3-6 | tr '\t' ' ')
check "game asked fullscreen before mapping: covers the whole output" "[ \"$W\" = \"$OB\" ]"
check "client got the fullscreen state" "grep -q 'fullscreen=1' $OUT/game1.log"
check "compositor sees the async tearing hint" "[ \"$(gf 3)\" = Jogo ] && [ \"$(gf 4)\" = 1 ]"
F1=$(( $(gf 6) + $(gf 7) )); sleep 1; F2=$(( $(gf 6) + $(gf 7) ))
check "every frame asks for a tearing flip (done $(gf 6), refused $(gf 7))" "[ $F2 -gt $((F1 + 20)) ]"
check "tearing flips accepted by the backend, last frame tore, game alive" "[ $(gf 6) -gt 0 ] && [ $(gf 5) = 1 ] && kill -0 $GP"
check "VRR asked, refused by headless, remembered (no retry storm)" "[ \"$(gf 8)\" = 0 ] && [ \"$(gf 9)\" = 1 ]"
grim $OUT/t34-fullscreen.png
python3 - $OUT/t34-fullscreen.png <<'P' > /tmp/px
import sys,zlib,struct
d=open(sys.argv[1],'rb').read();i=8;w=h=0;idat=b''
while i<len(d):
  n,=struct.unpack('>I',d[i:i+4]);t=d[i+4:i+8];c=d[i+8:i+8+n]
  if t==b'IHDR': w,h=struct.unpack('>II',c[:8]);bpp=4 if c[9]==6 else 3
  if t==b'IDAT': idat+=c
  i+=12+n
r=zlib.decompress(idat);st=w*bpp+1
def row(y):
  out=bytearray(w*bpp);prev=bytearray(w*bpp)
  for yy in range(y+1):
    f=r[yy*st];line=bytearray(r[yy*st+1:(yy+1)*st])
    for x in range(len(line)):
      a=line[x-bpp] if x>=bpp else 0;b=prev[x];c2=prev[x-bpp] if x>=bpp else 0
      if f==1:line[x]=(line[x]+a)&255
      elif f==2:line[x]=(line[x]+b)&255
      elif f==3:line[x]=(line[x]+(a+b)//2)&255
      elif f==4:
        p=a+b-c2;pa,pb,pc=abs(p-a),abs(p-b),abs(p-c2)
        line[x]=(line[x]+(a if pa<=pb and pa<=pc else b if pb<=pc else c2))&255
    prev=line
  return prev
for y in (2,h-3):
  l=row(y);print(y,l[0],l[1],l[2])
P
check "game on top of the bar: no title bar, no taskbar, green edge to edge" "awk '{if(!(\$2<40&&\$3>80&&\$4<70))e=1}END{exit e}' /tmp/px"
wtype -M logo -k Left -m logo; sleep 0.3
check "Win+Left does not snap a fullscreen game" "[ \"$(win Jogo | cut -f3-6 | tr '\t' ' ')\" = \"$OB\" ]"
kill $GP; wait $GP 2>/dev/null; sleep 0.5
check "game closed: nothing fullscreen, back to the desktop" "[ \"$(gf 3)\" = - ] && [ \"$(gf 5)\" = 0 ]"
$G --vsync --title Vsync 2>/dev/null & GP=$!; wait_win Vsync; sleep 0.8
check "vsync game: fullscreen but no tearing asked" "[ \"$(gf 3)\" = Vsync ] && [ \"$(gf 4)\" = 0 ] && [ \"$(gf 5)\" = 0 ]"
kill $GP; wait $GP 2>/dev/null; sleep 0.3
echo "tearing = off" >> $XDG_CONFIG_HOME/xplora-de/xde.conf; sleep 0.5
R0=$(gf 7)
$G --title Off 2>/dev/null & GP=$!; wait_win Off; sleep 0.8
check "tearing = off in xde.conf: async hint ignored" "[ \"$(gf 3)\" = Off ] && [ \"$(gf 7)\" = $R0 ] && [ \"$(gf 10)\" = 0 ]"
kill $GP; wait $GP 2>/dev/null; sleep 0.3
sed -i '/^tearing/d' $XDG_CONFIG_HOME/xplora-de/xde.conf; sleep 0.5
$G --windowed --title Janela 2>/dev/null & GP=$!; wait_win Janela; sleep 0.5
check "windowed game: normal window, not fullscreen" "[ \"$(gf 3)\" = - ] && [ \"$(win Janela | cut -f3-6 | tr '\t' ' ')\" != \"$OB\" ]"
grim $OUT/t34-windowed.png
kill $GP; wait $GP 2>/dev/null
$G --title Lock 2>/dev/null & GP=$!; wait_win Lock; sleep 0.5
wtype -M logo -k l -m logo; sleep 1.5
check "Win+L over a fullscreen game: lock wins, no tearing while locked" "dump | grep -q '^lock.1.1' && [ \"$(gf 5)\" = 0 ]"
grim $OUT/t34-locked.png
kill $GP; pkill -x xde-lock; pkill foot
summary

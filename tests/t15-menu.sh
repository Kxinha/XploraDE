# 1.5 Start menu: open/close, pinned grid launch, .desktop search, keyboard, hidden entries.
source /proj/tests/lib.sh
A=/tmp/data/applications; mkdir -p $A/sub
export XDG_DATA_HOME=/tmp/data XDG_DATA_DIRS=/usr/share XDG_CURRENT_DESKTOP=XploraDE
cat > $A/org.xplora.Xplora.desktop <<D
[Desktop Entry]
Type=Application
Name=Xplora
Name[pt_BR]=Xplora Arquivos
Exec=foot -T XploraFake sleep 30 %U
D
cat > $A/calc.desktop <<D
[Desktop Entry]
Type=Application
Name=Calculator
Name[pt_BR]=Calculadora
Exec=sh -c "grep SigIgn /proc/self/status > /tmp/launched-calc"
D
cat > $A/sub/notes.desktop <<D
[Desktop Entry]
Type=Application
Name=Bloco
Keywords=kwsearch;texto;
Exec=touch /tmp/launched-kw
D
printf '[Desktop Entry]\nType=Application\nName=Segredo\nNoDisplay=true\nExec=touch /tmp/launched-hidden\n' > $A/hidden.desktop
printf '[Desktop Entry]\nType=Application\nName=SoKde\nOnlyShowIn=KDE;\nExec=touch /tmp/launched-kde\n' > $A/kde.desktop
export LANG=pt_BR.UTF-8
xde_start
for i in $(seq 50); do dump | grep -q "^layer.xde-bar" && break; sleep 0.1; done
start(){ N=$(dump | grep -c "^win"); ctl cursor $(( (1280-((N+1)*40+N*4))/2 + 20 )) 696; ctl press 0; ctl release 0; sleep 0.3; }
menu_up(){ dump | grep -q $'^layer\txde-start.*\t1$'; }
BP=$(pgrep -x xde-bar)
P0=$(awk '/^Pss:/{print $2}' /proc/$BP/smaps_rollup)
start
check "Start click opens menu" menu_up
IFS=$'\t' read _ _ _ MX MY MW MH _ <<<"$(dump | grep $'^layer\txde-start')"
check "menu 640x600 centered above bar ($MX,$MY)" "[ $MX = 320 ] && [ $MY = 60 ] && [ $MW = 640 ]"
grim $OUT/t15-pinned.png
ctl cursor $((320+32+45)) $((60+124+40)); ctl press 0; ctl release 0
check "click pinned Xplora launches it" "wait_win XploraFake"
check "menu closes after launch" "! menu_up"
start; wtype calc; sleep 0.3; grim $OUT/t15-search.png
wtype -k Return; sleep 0.5
check "type + Enter launches Calculadora" "[ -f /tmp/launched-calc ]"
check "launched app does not inherit ignored SIGCHLD" "[ \$(( 0x\$(awk '{print \$2}' /tmp/launched-calc) & 0x10000 )) = 0 ]"
start; wtype kwsearch; wtype -k Return; sleep 0.5
check "Keywords= match (subdir entry)" "[ -f /tmp/launched-kw ]"
start; wtype segredo; sleep 0.2; grim $OUT/t15-none.png; wtype -k Return; sleep 0.3
check "NoDisplay entry not launchable" "[ ! -f /tmp/launched-hidden ]"
wtype -k Escape; sleep 0.2
check "Esc with text clears, menu stays" menu_up
wtype sokde; wtype -k Return; sleep 0.3
check "OnlyShowIn=KDE hidden" "[ ! -f /tmp/launched-kde ]"
wtype -k Escape; wtype -k Escape; sleep 0.3
check "second Esc closes menu" "! menu_up"
start; wtype -k Right; wtype -k Right; sleep 0.2; grim $OUT/t15-keysel.png
start; sleep 0.2
check "Start click again closes" "! menu_up"
start; ctl cursor 100 100; ctl press 0; ctl release 0; sleep 0.3
check "click on desktop closes" "! menu_up"
IFS=$'\t' read _ _ X Y W H _ <<<"$(win XploraFake)"
start; ctl cursor $((X+W/2)) $((Y+H/2)); ctl press 0; ctl release 0; sleep 0.3
check "click on a window closes" "! menu_up"
for th in win11-dark dark; do echo "theme = $th" > $XDG_CONFIG_HOME/xplora-de/xde.conf; sleep 0.3; start; grim $OUT/t15-$th.png; start; done
P1=$(awk '/^Pss:/{print $2}' /proc/$BP/smaps_rollup)
check "bar PSS after closing menu ${P0}->${P1} kB (<1 MB growth)" "[ $((P1-P0)) -lt 1024 ]"
T0=$(awk '{print $14+$15}' /proc/$BP/stat); sleep 3; T1=$(awk '{print $14+$15}' /proc/$BP/stat)
check "bar idle after menu use" "[ $T0 = $T1 ]"
ctl quit
summary

# 5.3 application menu: Favorites first, categories, right click menu (pin, add to desktop), keyboard.
source /proj/tests/lib.sh
A=/tmp/data/applications; mkdir -p $A
export XDG_DATA_HOME=/tmp/data XDG_DATA_DIRS=/usr/share XDG_CURRENT_DESKTOP=XploraDE
mk(){ printf '[Desktop Entry]\nType=Application\nName=%s\nCategories=%s\nExec=touch /tmp/launched-%s\n' "$1" "$2" "$1" > $A/$1.desktop; }
for n in Alfa Bravo Charlie Delta Echo Foxtrot Golf Hotel India Juliett Kilo Lima; do mk $n "Utility;"; done
mk Gamex "Game;"; mk Paint "Graphics;"
export HOME=/tmp/home; rm -rf $HOME; mkdir -p $HOME/Desktop $HOME/.config
xde_start
for i in $(seq 50); do dump | grep -q "^layer.xde-bar" && break; sleep 0.1; done
C=$XDG_CONFIG_HOME/xplora-de/xde.conf
start(){ ctl cursor $(tile 0); ctl press 0; ctl release 0; sleep 0.3; }
menu_up(){ dump | grep -q $'^layer\txde-start.*\t1$'; }
start
check "menu open" menu_up
IFS=$'\t' read _ _ _ MX MY MW MH _ <<<"$(dump | grep $'^layer\txde-start')"
# right click the first favorite (cells of 93 x 90 from 204,68)
CX=$((MX+204+46)); CY=$((MY+68+45))
ctl cursor $CX $CY; ctl press 1; ctl release 1; sleep 0.2
grim $OUT/t50-ctx.png
# "Pin/Unpin" is row 2 of the popup (opened at the cursor, rows of 32 from +4)
ctl cursor $((CX+40)) $((CY+4+32+16)); ctl press 0; ctl release 0; sleep 0.3
check "unpin from right click saves pinned list" "grep -q '^pinned' $C && ! grep -q 'foot.desktop' $C && grep -q Alfa.desktop $C"
check "menu stays open after unpin" menu_up
grim $OUT/t50-unpinned.png
# Add to Desktop on the new first cell (row 3)
ctl cursor $CX $CY; ctl press 1; ctl release 1; sleep 0.2
ctl cursor $((CX+40)) $((CY+4+64+16)); ctl press 0; ctl release 0; sleep 0.5
check "Add to Desktop copies the launcher" "ls $HOME/Desktop/*.desktop >/dev/null 2>&1"
# All Applications: second category (rows of 34 from 68)
cat_(){ ctl cursor $((MX+100)) $((MY+68+$1*34+17)); ctl press 0; ctl release 0; sleep 0.3; }
cat_ 1
grim $OUT/t50-all.png
wtype -k Page_Down; wtype -k Page_Down; wtype -k Up; wtype -k Up; sleep 0.2;  # Paint, above the two system entries
 grim $OUT/t50-all-scrolled.png
wtype -k Return; sleep 0.5
check "keyboard in All Applications launches a lower entry" "ls /tmp/launched-* >/dev/null 2>&1"
# a category, then an app of its list (rows of 40 from 68)
start; grim $OUT/t50-fav.png
N0=$(ls /tmp/launched-* | wc -l)
cat_ 2; grim $OUT/t50-cat.png
ctl cursor $((MX+400)) $((MY+68+20)); ctl press 0; ctl release 0; sleep 0.5
check "a category row launches" "[ \$(ls /tmp/launched-* | wc -l) -gt $N0 ]"
# arrows and Tab walk the categories without the mouse
start; wtype -k Tab; wtype -k Tab; sleep 0.2; grim $OUT/t50-tab.png; wtype -k Escape; sleep 0.2
check "Esc closes it" "! menu_up"
BP=$(pgrep -x xde-bar)
check "bar alive" "kill -0 $BP"
ctl quit
summary

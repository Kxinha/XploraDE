# 5.3 Start menu: All apps list, right click menu (pin, add to desktop), KDE style with Favorites first.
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
start(){ N=$(dump | grep -c "^win"); ctl cursor $(( (1280-((N+1)*40+N*4))/2 + 20 )) 696; ctl press 0; ctl release 0; sleep 0.3; }
menu_up(){ dump | grep -q $'^layer\txde-start.*\t1$'; }
start
check "menu open" menu_up
# right click first pinned cell (menu at 320,60; cell 0 at 32,124)
ctl cursor $((320+32+45)) $((60+124+40)); ctl press 1; ctl release 1; sleep 0.2
grim $OUT/t50-ctx.png
# "Pin/Unpin" is row 2 of the popup (opened at the cursor, rows of 32 from +4)
ctl cursor $((320+32+45+40)) $((60+124+40+4+32+16)); ctl press 0; ctl release 0; sleep 0.3
check "unpin from right click saves pinned list" "grep -q '^pinned' $C && ! grep -q 'foot.desktop' $C && grep -q Alfa.desktop $C"
check "menu stays open after unpin" menu_up
grim $OUT/t50-unpinned.png
# Add to Desktop on the new first cell (row 3)
ctl cursor $((320+32+45)) $((60+124+40)); ctl press 1; ctl release 1; sleep 0.2
ctl cursor $((320+32+45+40)) $((60+124+40+4+64+16)); ctl press 0; ctl release 0; sleep 0.5
check "Add to Desktop copies the launcher" "ls $HOME/Desktop/*.desktop >/dev/null 2>&1"
# All apps
ctl cursor $((320+640-32-56)) $((60+98)); ctl press 0; ctl release 0; sleep 0.3
grim $OUT/t50-all.png
wtype -k Page_Down; wtype -k Page_Down; sleep 0.2; grim $OUT/t50-all-scrolled.png
wtype -k Return; sleep 0.5
check "keyboard in All apps launches a lower entry" "ls /tmp/launched-* >/dev/null 2>&1"
# KDE style
echo "menu_style = kde" >> $C; sleep 0.3
start; sleep 0.2
grim $OUT/t50-kde-fav.png
ctl cursor $((320+100)) $((60+80+36+17)); sleep 0.2; grim $OUT/t50-kde-all.png
ctl cursor $((320+100)) $((60+80+36*2+17)); sleep 0.2; grim $OUT/t50-kde-cat.png
ctl cursor $((320+300)) $((60+80+20)); ctl press 0; ctl release 0; sleep 0.5
check "KDE category row launches" "[ \$(ls /tmp/launched-* | wc -l) -ge 2 ]"
BP=$(pgrep -x xde-bar)
check "bar alive" "kill -0 $BP"
ctl quit
summary

# 4.6b desktop: icons of ~/Desktop with real theme icons, selection, double click,
# right click menu (new folder / text / shortcut, display settings), rename, trash.
source /proj/tests/lib.sh
export HOME=/tmp/home; rm -rf $HOME; mkdir -p $HOME/Desktop/Fotos $HOME/.config
export XDG_DATA_HOME=/tmp/data XDG_DATA_DIRS=/usr/share PATH=/proj/build:$PATH
A=$XDG_DATA_HOME/applications; mkdir -p $A
echo hello > $HOME/Desktop/notes.txt
cat > $HOME/Desktop/term.desktop <<D
[Desktop Entry]
Type=Application
Name=My Terminal
Icon=foot
Exec=touch /tmp/launched-desk
D
cat > $A/calc.desktop <<D
[Desktop Entry]
Type=Application
Name=Calculator
Icon=accessories-calculator
Exec=touch /tmp/launched-calc
D
rm -f /tmp/launched-desk /tmp/launched-calc
xde_start
for i in $(seq 50); do dump | grep -q "^layer.xde-bar" && break; sleep 0.1; done
bctl(){ echo "$*" > $XDG_RUNTIME_DIR/xde-bar.ctl; sleep 0.25; }
geom(){ rm -f /tmp/g; bctl geom /tmp/g; for i in $(seq 20); do [ -s /tmp/g ] && break; sleep 0.05; done; cat /tmp/g; }
item(){ geom | awk -F'\t' -v n="$1" '$1=="ditem"&&$3==n'; }
ixy(){ item "$1" | awk -F'\t' '{print $5" "$6}'; }
sel(){ item "$1" | cut -f7; }
mitem(){ geom | awk -F'\t' -v n="$1" '$1=="dmenu"&&$3==n{print $4" "$5}'; }
menu(){ read MX MY <<<"$(mitem "$1")"; click $MX $MY; }
dcount(){ geom | awk -F'\t' '$1=="desk"{print $3}'; }
first(){ geom | awk -F'\t' '$1=="ditem"&&$2==0{print $3}'; }
nsel(){ geom | awk -F'\t' '$1=="ditem"&&$7==1' | wc -l; }
click(){ ctl cursor $1 $2; ctl press ${3:-0}; ctl release ${3:-0}; }
sleep 0.5
check "desktop lists the 3 items of ~/Desktop" '[ "$(dcount)" = 3 ]'
check "folder first, launcher shows its Name=" '[ "$(first)" = Fotos ] && item term.desktop | grep -q "My Terminal"' 
grim $OUT/t46-desktop.png
read X Y <<<"$(ixy notes.txt)"
click $X $Y; sleep 0.2
check "click selects an icon" '[ "$(sel notes.txt)" = 1 ] && [ "$(sel Fotos)" = 0 ]' 
read X Y <<<"$(ixy term.desktop)"
click $X $Y; click $X $Y; sleep 0.6
check "double click runs the launcher" "[ -f /tmp/launched-desk ]"
# right click on empty space -> menu
click 700 400 1; sleep 0.4
check "right click on the desktop opens the menu" "[ -n \"$(mitem 'New folder')\" ] && [ -n \"$(mitem 'Display settings')\" ]"
grim $OUT/t46-menu.png
menu 'New folder'; sleep 0.5
check "New folder creates it and starts renaming" '[ -d "$HOME/Desktop/New folder" ] && [ "$(item "New folder" | cut -f8)" = 1 ]' 
grim $OUT/t46-rename.png
wtype 'Projetos'; wtype -k Return; sleep 0.5
check "typing + Enter renames the folder" "[ -d $HOME/Desktop/Projetos ] && [ ! -e \"$HOME/Desktop/New folder\" ]"
click 700 300 1; sleep 0.3
menu 'New text document'; sleep 0.4
wtype 'todo'; wtype -k Return; sleep 0.5
check "New text document keeps .txt when typing a name" "[ -f $HOME/Desktop/todo.txt ]"
read X Y <<<"$(ixy notes.txt)"
click $X $Y; sleep 0.2; wtype -k F2; sleep 0.2; wtype 'lista'; wtype -k Return; sleep 0.5
check "F2 renames the selected file" "[ -f $HOME/Desktop/lista.txt ] && [ ! -e $HOME/Desktop/notes.txt ]"
read X Y <<<"$(ixy lista.txt)"
click $X $Y; sleep 0.2; wtype -k Delete; sleep 0.5
check "Delete moves to the Trash with a trashinfo" "[ ! -e $HOME/Desktop/lista.txt ] && [ -f $XDG_DATA_HOME/Trash/files/lista.txt ] && grep -q 'Path=/tmp/home/Desktop/lista.txt' $XDG_DATA_HOME/Trash/info/lista.txt.trashinfo"
touch $HOME/Desktop/external.png; sleep 0.5
check "a file created outside shows up by itself" '[ -n "$(item external.png)" ]' 
# rubber band selects several
ctl cursor 2 2; ctl press 0; ctl cursor 60 60; ctl cursor 160 330; sleep 0.2
grim $OUT/t46-band.png
ctl release 0; sleep 0.2
check "rubber band selects the icons it touches" '[ "$(nsel)" -ge 3 ]' 
# New shortcut -> Start menu in pick mode -> Calculator
click 700 400 1; sleep 0.3
menu 'New shortcut'; sleep 0.6
grim $OUT/t46-pick.png
wtype 'calc'; sleep 0.3; wtype -k Return; sleep 0.6
check "New shortcut copies the picked app to the desktop" "[ -x $HOME/Desktop/calc.desktop ] && grep -q accessories-calculator $HOME/Desktop/calc.desktop && [ ! -f /tmp/launched-calc ]"
# clicking the desktop deactivates the active window, like Windows
foot -T Janela sleep 60 & wait_win Janela; sleep 0.4
check "window active before" '[ "$(win Janela | cut -f7)" = 1 ]' 
click 1100 600; sleep 0.3
check "click on the desktop leaves no window active" '[ "$(win Janela | cut -f7)" = 0 ]' 
click 1100 300 1; sleep 0.3
menu 'Display settings' 
check "Display settings opens Settings" "wait_win Settings"
sleep 0.5; grim $OUT/t46-settings.png
summary

#!/bin/bash
# README screenshots: tests/dev.sh 'bash /proj/docs/screenshots.sh >/tmp/s.log 2>&1'
# Headless 1920x1080, Windows 11 dark theme, Papirus icons, made up apps (no personal data).
export XDE_HEADLESS_SIZE=1920x1080 XDE_KDE_MENU=1 OUT=/tmp/shots
export HOME=/tmp/home XDG_DATA_HOME=/tmp/home/.local/share USER=tester
mkdir -p $HOME/Desktop $XDG_DATA_HOME/applications /tmp/cfg/xplora-de
python3 /proj/docs/make-wallpaper.py /tmp/wall.png
cat > /tmp/cfg/xplora-de/xde.conf <<C
theme = win11-dark
wallpaper = /tmp/wall.png
menu_style = win11
icon_theme = Papirus-Dark
C
app(){ # id name icon
  printf '[Desktop Entry]\nType=Application\nName=%s\nIcon=%s\nExec=foot -T "%s" -a %s sh -c "sleep 600"\n' "$2" "$3" "$2" "$1" > $XDG_DATA_HOME/applications/$1.desktop; }
app org.kde.dolphin Files system-file-manager
app firefox Firefox firefox
app org.kde.konsole Terminal utilities-terminal
app thunderbird Thunderbird thunderbird
app code "Visual Studio Code" visual-studio-code
app gimp GIMP gimp
app vlc VLC vlc
app steam Steam steam
app obs "OBS Studio" com.obsproject.Studio
app libreoffice-writer Writer libreoffice-writer
app org.kde.kcalc Calculator accessories-calculator
app spotify Spotify spotify
printf 'taskpins = org.kde.dolphin.desktop;firefox.desktop;org.kde.konsole.desktop;code.desktop;steam.desktop;\n' > /tmp/cfg/xplora-de/bar.conf
cp $XDG_DATA_HOME/applications/{firefox,org.kde.dolphin,steam}.desktop $HOME/Desktop/
source /proj/tests/lib.sh
export XDE_LOCKER=/proj/build/xde-lock
xde_start
for i in $(seq 80); do dump | grep -q "^layer.xde-bar" && break; sleep 0.1; done
sleep 1.5
bar(){ echo "$1" > $XDG_RUNTIME_DIR/xde-bar.ctl; sleep 0.8; }
grim $OUT/01-desktop.png
# windows
foot -T "Terminal" -a org.kde.konsole -w 900x560 sh -c 'printf "\033[1;34m  Xplora DE\033[0m  pure Wayland, wlroots 0.20, C, no toolkit\n\n"; ls -la --color=always /usr/share | head -22; sleep 600' & wait_win Terminal
foot -T "Notes" -a org.kde.kate -w 760x480 sh -c 'printf "Shopping list\n\n- coffee\n- bread\n- batteries\n"; sleep 600' & wait_win Notes
sleep 0.6
grim $OUT/02-windows.png
# Start menu
bar start; sleep 0.4; grim $OUT/03-start.png; bar start
# snap: Notes left, Terminal right
ctl focus Notes; wtype -M logo -k Left -m logo; sleep 0.4
ctl focus Terminal; wtype -M logo -k Right -m logo; sleep 0.6
grim $OUT/05-snap.png
# Alt+Tab
wtype -M alt -k Tab -s 1800 & WT=$!; sleep 0.8; grim $OUT/06-alttab.png; wait $WT; sleep 0.4
# clipboard history
wl-copy "ssh tester@192.0.2.10"; sleep 0.3; wl-copy "Meeting moved to 3 pm"; sleep 0.3
wl-copy "https://github.com/Kxinha/XploraDE"; sleep 0.3
bar clip; grim $OUT/07-clipboard.png; bar clip
# Settings
/proj/build/xde-settings >/tmp/settings.log 2>&1 & wait_win Settings; sleep 1.2
ctl focus Settings; grim $OUT/08-settings.png
pkill -x xde-settings; sleep 0.5
# light theme for contrast
sed -i 's/^theme = .*/theme = win11-light/' /tmp/cfg/xplora-de/xde.conf; sleep 0.8
bar start; sleep 0.4; grim $OUT/09-light-start.png; bar start
sed -i 's/^theme = .*/theme = win11-dark/' /tmp/cfg/xplora-de/xde.conf; sleep 0.8
# lock screen (last: it stays locked)
wtype -M logo -k l -m logo; sleep 2; grim $OUT/10-lock.png
wtype -k space; sleep 1; grim $OUT/11-lock-signin.png
mkdir -p /proj/docs/screenshots; cp $OUT/*.png /proj/docs/screenshots/
ls /proj/docs/screenshots
kill $XDE_PID 2>/dev/null; pkill foot; exit 0

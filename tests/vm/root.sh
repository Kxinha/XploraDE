#!/bin/bash
# Runs as root inside the Arch test VM (tests/vm-session.sh).
# setup: install the real package + greetd, point greetd at `xde -g`, reboot.
# run:   real boot on DRM (virtio-gpu): greeter → login → Xplora DE session → logout → greeter.
URL=$1 PH=$2
post() { curl -fsS -m 30 -X POST --data-binary @- "$URL/r/$1" >/dev/null 2>&1 || true; }
say() { echo "$*" | tee -a /var/log/xdetest.log /dev/ttyS0 | post vm.log; }
chk() { if eval "$2"; then say "PASS $1"; else say "FAIL $1"; fi; }
shot() { WAYLAND_DISPLAY=$1 grim /tmp/$2.png 2>/dev/null && post $2.png </tmp/$2.png; }
case $PH in
setup)
  say "setup start"
  pacman -Syu --noconfirm --needed greetd grim wtype foot procps-ng icewm xorg-server xorg-xinit xterm xorg-xwayland >/tmp/pac.log 2>&1 || { say "FAIL pacman"; tail -5 /tmp/pac.log | post vm.log; }
  curl -fsS -o /tmp/xde.pkg.tar.zst "$URL/files/xde.pkg.tar.zst"
  pacman -U --noconfirm /tmp/xde.pkg.tar.zst >>/tmp/pac.log 2>&1; chk "package installs with its deps" "pacman -Q xplora-de"
  echo 'tester:senha123' | chpasswd; usermod -c 'Tester Silva' tester
  mkdir -p /opt/xdetest/sess; cp /usr/share/wayland-sessions/xplora-de.desktop /opt/xdetest/sess/
  printf '[Desktop Entry]\nName=IceWM\nExec=startx /usr/bin/icewm-session\n' > /opt/xdetest/sess/icewm.desktop
  sed 's#^command = .*#command = "env XDE_CTL=/tmp/xde-greeter.ctl XDE_SESSIONS_DIR=/opt/xdetest/sess xde -g"#' /usr/share/xplora-de/greetd/config.toml > /etc/greetd/config.toml
  systemctl enable greetd >/dev/null 2>&1
  mkdir -p /opt/xdetest; curl -fsS -o /opt/xdetest/root.sh "$URL/files/root.sh"
  cat > /etc/systemd/system/xdetest.service <<U
[Unit]
After=greetd.service
[Service]
Type=oneshot
ExecStart=/bin/bash /opt/xdetest/root.sh $URL run
[Install]
WantedBy=multi-user.target
U
  systemctl enable xdetest >/dev/null 2>&1
  say "setup done, rebooting"; systemctl disable cloud-init cloud-init-main cloud-final cloud-config >/dev/null 2>&1; reboot ;;
run)
  pss() { for p in "$@"; do awk '/^Pss:/{s+=$2}END{print s+0}' /proc/$p/smaps_rollup 2>/dev/null; done | awk '{s+=$1}END{print s+0}'; }
  sleep 4
  G=$(pgrep -u greeter -x xde | head -1)
  chk "greetd started xde -g as greeter" "[ -n \"$G\" ] && tr '\\0' ' ' </proc/$G/cmdline | grep -q -- '-g'"
  chk "compositor drives the real GPU (DRM)" "ls -l /proc/$G/fd 2>/dev/null | grep -q /dev/dri/card"
  chk "greeter on screen" "pgrep -u greeter -x xde-greeter >/dev/null && ! pgrep -x xde-bar >/dev/null"
  GU=$(id -u greeter); GW=/run/user/$GU/wayland-0
  [ -S $GW ] || GW=$(ls /run/user/$GU/wayland-* 2>/dev/null | grep -v lock | head -1)
  shot $GW greeter-clock
  echo "cursor 600 300" > /tmp/xde-greeter.ctl; echo "press 0" > /tmp/xde-greeter.ctl; echo "release 0" > /tmp/xde-greeter.ctl; sleep 0.5
  WAYLAND_DISPLAY=$GW wtype 'errada'; WAYLAND_DISPLAY=$GW wtype -k Return; sleep 4
  shot $GW greeter-wrong
  chk "wrong password keeps the greeter" "pgrep -u greeter -x xde-greeter >/dev/null && ! pgrep -u tester -x xde >/dev/null"
  # greeter PSS on DRM
  for p in $(pgrep -u greeter -x xde) $(pgrep -u greeter -x xde-greeter); do awk '/^Pss:/{s+=$2}END{print s}' /proc/$p/smaps_rollup; done | awk '{s+=$1}END{print "greeter PSS KB " s}' | tee -a /dev/ttyS0 | post vm.log
  WAYLAND_DISPLAY=$GW wtype 'senha123'; WAYLAND_DISPLAY=$GW wtype -k Return
  for i in $(seq 60); do pgrep -u tester -x xde-bar >/dev/null && break; sleep 0.5; done; sleep 3
  T=$(pgrep -u tester -x xde | head -1)
  chk "login starts the Xplora DE session as tester" "[ -n \"$T\" ] && pgrep -u tester -x xde-bar >/dev/null"
  chk "greeter compositor gone after login" "! pgrep -u greeter -x xde >/dev/null"
  chk "session env XploraDE + logind session" "tr '\\0' '\\n' </proc/$T/environ | grep -qx XDG_CURRENT_DESKTOP=XploraDE && loginctl list-sessions --no-legend | grep -q tester"
  chk "session drives the GPU" "ls -l /proc/$T/fd | grep -q /dev/dri/card"
  shot /run/user/1000/wayland-0 session
  chk "no Xwayland before any X app" "! pgrep -x Xwayland >/dev/null"
  XD=$(tr '\0' '\n' </proc/$(pgrep -u tester -x xde-bar)/environ | sed -n 's/^DISPLAY=//p')
  su tester -c "DISPLAY=$XD xterm -T XNaVM -geometry 90x24 &" ; sleep 5
  chk "X app (xterm) runs on DRM session via lazy Xwayland" "pgrep -u tester -x Xwayland >/dev/null && pgrep -u tester -x xterm >/dev/null"
  shot /run/user/1000/wayland-0 session-xterm
  say "XWAYLAND+xterm open: xde+bar PSS KB $(pss $(pgrep -u tester -x xde) $(pgrep -u tester -x xde-bar)), Xwayland PSS KB $(pss $(pgrep -u tester -x Xwayland))"
  XWP=$(pgrep -u tester -x Xwayland); { echo "== Xwayland top maps"; awk '/^[0-9a-f]+-/{f=$6} /^Pss:/{a[f]+=$2} END{for(k in a) print a[k], k}' /proc/$XWP/smaps | sort -rn | head -12; } | post vm.log
  pkill -u tester -x xterm; sleep 12
  say "Xwayland after last X app closed: $(pgrep -x Xwayland >/dev/null && echo still-running || echo gone)"
  sleep 20
  for p in $(pgrep -u tester -x xde) $(pgrep -u tester -x xde-bar); do awk '/^Pss:/{s+=$2}END{print s}' /proc/$p/smaps_rollup; done | awk '{s+=$1}END{print "session PSS KB " s}' | tee -a /dev/ttyS0 | post vm.log
  chk "remembered tester + Xplora DE" "grep -q tester /var/cache/xde-greeter/state 2>/dev/null"
  pkill -TERM -u tester -x xde; sleep 6
  chk "logout returns to the greeter" "pgrep -u greeter -x xde-greeter >/dev/null && ! pgrep -u tester -x xde >/dev/null"
  GW=$(ls /run/user/$GU/wayland-* 2>/dev/null | grep -v lock | head -1); shot $GW greeter-again
  getent passwd greeter | post vm.log; ls -la ~greeter/.cache 2>&1 | post vm.log
  # where the memory goes (top mappings by PSS), default renderer
  login() { # $1 = F2 presses for the session
    GW=$(ls /run/user/$GU/wayland-* 2>/dev/null | grep -v lock | head -1)
    echo "cursor 600 300" > /tmp/xde-greeter.ctl; echo "press 0" > /tmp/xde-greeter.ctl; echo "release 0" > /tmp/xde-greeter.ctl; sleep 0.5
    for i in $(seq $1); do WAYLAND_DISPLAY=$GW wtype -k F2; done
    WAYLAND_DISPLAY=$GW wtype 'senha123'; WAYLAND_DISPLAY=$GW wtype -k Return; sleep 25; }
  ticks() { for p in "$@"; do awk '{print $14+$15}' /proc/$p/stat 2>/dev/null; done | awk '{s+=$1}END{print s+0}'; }
  idle() { local a=$(ticks "$@"); sleep 60; echo $(( $(ticks "$@") - a )); }
  pss() { for p in "$@"; do awk '/^Pss:/{s+=$2}END{print s+0}' /proc/$p/smaps_rollup 2>/dev/null; done | awk '{s+=$1}END{print s+0}'; }
  top() { awk '/^[0-9a-f]+-/{f=$6} /^Pss:/{a[f]+=$2} END{for(k in a) print a[k], k}' /proc/$1/smaps | sort -rn | head -12; }
  wait_greeter() { for i in $(seq 40); do pgrep -u greeter -x xde-greeter >/dev/null && return; sleep 0.5; done; }
  wait_greeter; sleep 2; login 0
  T=$(pgrep -u tester -x xde | head -1); { echo "== xde default renderer top maps"; top $T; } | post vm.log
  chk "software GPU: picks pixman by itself (no LLVM mapped)" "! grep -q libLLVM /proc/$T/maps"
  say "XDE default PSS KB $(pss $(pgrep -u tester -x xde) $(pgrep -u tester -x xde-bar))"
  say "XDE idle ticks/60s $(idle $(pgrep -u tester -x xde) $(pgrep -u tester -x xde-bar))"
  pkill -TERM -u tester -x xde; wait_greeter; sleep 2
  echo WLR_RENDERER=gles2 >> /etc/environment
  login 0
  T=$(pgrep -u tester -x xde | head -1); { echo "== xde forced GL top maps"; top $T; } | post vm.log
  chk "forced GL still works (WLR_RENDERER wins)" "grep -q libLLVM /proc/$T/maps"
  shot /run/user/1000/wayland-0 session-gl
  say "XDE forced GL PSS KB $(pss $(pgrep -u tester -x xde) $(pgrep -u tester -x xde-bar))"
  pkill -TERM -u tester -x xde; wait_greeter; sleep 2
  sed -i '/WLR_RENDERER/d' /etc/environment
  login 1
  X=$(pgrep -x Xorg | head -1)
  chk "IceWM session up through our greeter" "[ -n \"$X\" ] && pgrep -u tester -x icewm >/dev/null"
  { echo "== Xorg top maps"; top $X; } | post vm.log
  say "ICEWM PSS KB $(pss $X $(pgrep -u tester -x icewm-session) $(pgrep -u tester -x icewm) $(pgrep -u tester -x icewmbg) $(pgrep -u tester -x icewmtray) $(pgrep -u tester -x xinit))"
  say "ICEWM idle ticks/60s $(idle $X $(pgrep -u tester -x icewm) $(pgrep -u tester -x icewm-session) $(pgrep -u tester -x icewmbg) $(pgrep -u tester -x icewmtray))"
  pkill -TERM -u tester -x icewm-session; sleep 3; pkill -u tester -x xinit; wait_greeter; sleep 2
  # IceWM best case: no glamor (no GL in Xorg at all)
  mkdir -p /etc/X11/xorg.conf.d; printf 'Section "Device"\n Identifier "gpu"\n Driver "modesetting"\n Option "AccelMethod" "none"\nEndSection\n' > /etc/X11/xorg.conf.d/20-noaccel.conf
  for i in $(seq 20); do pgrep -x Xorg >/dev/null || break; sleep 0.5; done; sleep 3
  login 0  # IceWM is now the remembered session
  X=$(pgrep -x Xorg | head -1)
  post xorg-nogl.log < /home/tester/.local/share/xorg/Xorg.0.log
  chk "IceWM with AccelMethod none up" "[ -n \"$X\" ] && pgrep -u tester -x icewm >/dev/null"
  say "ICEWM-NOGL PSS KB $(pss $X $(pgrep -u tester -x icewm-session) $(pgrep -u tester -x icewm) $(pgrep -u tester -x icewmbg) $(pgrep -u tester -x icewmtray) $(pgrep -u tester -x xinit))"
  say "ICEWM-NOGL idle ticks/60s $(idle $X $(pgrep -u tester -x icewm) $(pgrep -u tester -x icewm-session) $(pgrep -u tester -x icewmbg) $(pgrep -u tester -x icewmtray))"
  pkill -TERM -u tester -x icewm-session; sleep 3; pkill -u tester -x xinit; wait_greeter
  # removable like any package
  pacman -R --noconfirm xplora-de >/dev/null 2>&1
  chk "pacman -R removes it" "! pacman -Q xplora-de 2>/dev/null && [ ! -e /usr/bin/xde ] && [ ! -e /usr/share/wayland-sessions/xplora-de.desktop ] && [ ! -e /var/cache/xde-greeter ]"
  say "VMDONE"; sleep 2; poweroff ;;
esac

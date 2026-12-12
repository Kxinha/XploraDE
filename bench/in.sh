#!/bin/bash
# One measurement run, inside the container. Usage: bench/in.sh xde|icewm
# Prints: session pss0_kb pss3_kb idle_ticks threads startup_ms procs
set -u
S=$1; IDLE=${IDLE:-60}
export XDG_RUNTIME_DIR=/tmp/xdg; mkdir -p -m 700 $XDG_RUNTIME_DIR
ms(){ date +%s%3N; }
pids=()
pss(){ local t=0; for p in "${pids[@]}"; do v=$(awk '/^Pss:/{print $2}' /proc/$p/smaps_rollup 2>/dev/null); t=$((t+${v:-0})); done; echo $t; }
ticks(){ local t=0; for p in "${pids[@]}"; do v=$(awk '{print $14+$15}' /proc/$p/stat 2>/dev/null); t=$((t+${v:-0})); done; echo $t; }
thr(){ local t=0; for p in "${pids[@]}"; do t=$((t+$(ls /proc/$p/task 2>/dev/null|wc -l))); done; echo $t; }
# session = every process that is not a test client, the bench shell or its tools
collect(){ pids=(); for p in $(pgrep -u $(id -u) -x "$1"); do pids+=($p); done; }
# Session bus for both sides (every real session has one); not counted in either.
eval $(dbus-daemon --session --fork --print-address=1 | sed 's/^/export DBUS_SESSION_BUS_ADDRESS=/')
# audio stack for both sessions, not counted (same as a real desktop has)
pipewire >/dev/null 2>&1 & sleep 0.5; wireplumber >/dev/null 2>&1 & sleep 1
pw-cli create-node adapter "{ factory.name=support.null-audio-sink node.name=spk node.description=Speakers media.class=Audio/Sink audio.position=[FL FR] object.linger=true }" >/dev/null; sleep 0.5
if [ $S = xde ]; then
  export WLR_BACKENDS=headless WLR_RENDERER=pixman WLR_LIBINPUT_NO_DEVICES=1 XDE_HEADLESS_SIZE=1280x720 XDE_DATA_DIR=/proj/data
  export XDE_BAR=/proj/build/xde-bar XDE_CTL=$XDG_RUNTIME_DIR/xde.ctl
  t0=$(ms); /proj/build/xde >/dev/null 2>&1 &
  # startup = until the taskbar is mapped on screen
  until [ -p $XDE_CTL ] && { echo "dump /tmp/st" > $XDE_CTL; sleep 0.005; grep -q $'^layer\txde-bar.*\t1$' /tmp/st 2>/dev/null; }; do sleep 0.005; done; t1=$(ms)
  export WAYLAND_DISPLAY=wayland-0
  NAMES="xde xde-bar"; CLIENT="foot -o font=DejaVuSansMono:size=10 sh -c 'sleep 600'"
else
  mkdir -p /tmp/xc && cp /proj/bench/xorg-dummy.conf /tmp/xc/
  t0=$(ms); /usr/lib/Xorg :1 -configdir /tmp/xc -logfile /tmp/x.log -noreset -nolisten tcp >/dev/null 2>&1 &
  export DISPLAY=:1
  until xprop -root >/dev/null 2>&1; do sleep 0.005; done
  icewm-session >/dev/null 2>&1 &
  until xprop -root _NET_SUPPORTING_WM_CHECK 2>/dev/null | grep -q window; do sleep 0.005; done; t1=$(ms)
  NAMES="Xorg icewm-session icewm icewmbg icewmtray"; CLIENT="xterm -fa DejaVuSansMono -fs 10 -e sh -c 'sleep 600'"
fi
sleep 3
all(){ pids=(); for n in $NAMES; do for p in $(pgrep -u $(id -u) -x "$n"); do pids+=($p); done; done; }
all; P0=$(pss); A=$(ticks); sleep $IDLE; all; B=$(ticks); TH=$(thr); PROCS=$(for p in "${pids[@]}"; do cat /proc/$p/comm; done | sort | tr '\n' ,)
for i in 1 2 3; do eval "$CLIENT" >/dev/null 2>&1 & done; sleep 4
all; P3=$(pss)
echo -e "$S\t$P0\t$P3\t$((B-A))\t$TH\t$((t1-t0))\t$PROCS"

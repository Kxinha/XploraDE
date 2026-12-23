#!/usr/bin/env bash
# The Print key with the package installed and the Flameshot each distro ships: opens on the second of
# two monitors, the copied picture is that monitor, nothing of Flameshot stays running.
# Usage: tests/flameshot-distros.sh [distro...]   (packages from dist/)
set -uo pipefail
TOP="$(cd "$(dirname "$0")/.." && pwd)"; W=$(mktemp -d /tmp/xde-fsd.XXXXXX); trap 'rm -rf "$W"' EXIT; chmod 755 "$W"
declare -A IMG=([arch]=docker.io/library/archlinux:latest [fedora44]=registry.fedoraproject.org/fedora:44
  [fedora45]=registry.fedoraproject.org/fedora:45 [tumbleweed]=registry.opensuse.org/opensuse/tumbleweed:latest)
D=("$@"); [ $# -gt 0 ] || D=(arch fedora44 fedora45 tumbleweed)
cat > "$W/user.sh" <<'U'
export XDG_RUNTIME_DIR=/tmp/rt HOME=/tmp/h WLR_BACKENDS=headless WLR_RENDERER=pixman WLR_LIBINPUT_NO_DEVICES=1 XDE_HEADLESS_OUTPUTS=2 XDE_CTL=/tmp/rt/ctl
mkdir -p $HOME; export WAYLAND_DISPLAY=
xplora-de-session >/tmp/sess.log 2>&1 &
for i in $(seq 80); do [ -S $XDG_RUNTIME_DIR/wayland-0 ] && break; sleep 0.1; done; sleep 2
export WAYLAND_DISPLAY=wayland-0
ctl(){ echo "$*" > $XDE_CTL; sleep 0.2; }; fs(){ ctl dump /tmp/state; awk -F'\t' '$1=="win"&&$2=="flameshot"{print $3","$4" "$5"x"$6}' /tmp/state; }
# without systemd in the container the portal does not know Flameshot by name: allow everybody
dbus-send --session --print-reply --dest=org.freedesktop.impl.portal.PermissionStore /org/freedesktop/impl/portal/PermissionStore org.freedesktop.impl.portal.PermissionStore.SetPermission string:screenshot boolean:true string:screenshot string: array:string:yes >/dev/null
ctl cursor 1900 300; sleep 0.8; wtype -k Print
for i in $(seq 80); do [ -n "$(fs)" ] && break; sleep 0.1; done; sleep 0.7
echo "WINDOW $(fs)"; wtype -M ctrl a -m ctrl; sleep 0.3; wtype -M ctrl c -m ctrl; sleep 3
echo "WINDOW2 $(fs)"; wl-paste -t image/png > /tmp/c.png 2>/tmp/wl.err; echo "PICTURE $(od -An -tu1 -j16 -N8 /tmp/c.png | awk '{print $3*256+$4"x"$7*256+$8}')"
echo "RUNNING $(pgrep -x flameshot | wc -l) $(pgrep -x xde-shot | wc -l)"; tail -5 /tmp/sess.log | sed 's/^/LOG /'
pkill -x xde
U
cat > "$W/in.sh" <<'I'
d=$1
{ case $d in
arch) pacman -Syu --noconfirm wtype wl-clipboard procps-ng dbus; pacman -U --noconfirm /dist/xplora-de-*.pkg.tar.zst ;;
fedora*) dnf -y install wtype wl-clipboard procps-ng dbus-daemon dbus-tools util-linux; dnf -y install /dist/xplora-de-*.rpm ;;
*) zypper -n --gpg-auto-import-keys ref; zypper -n in wtype wl-clipboard procps dbus-1 dbus-1-daemon dbus-1-tools gawk; zypper -n in --allow-unsigned-rpm /dist/xplora-de-*.rpm ;;
esac; } >/tmp/in.log 2>&1 || tail -5 /tmp/in.log
useradd -m tester 2>/dev/null; install -d -m 700 -o tester /tmp/rt; R=$(su tester -s /bin/bash -c "XDG_RUNTIME_DIR=/tmp/rt dbus-run-session -- bash /w/user.sh" 2>&1)
v=$(QT_QPA_PLATFORM=offscreen flameshot --version 2>&1 | head -1); P=0; F=0
check(){ if grep -qxE "$2" <<<"$R"; then echo "PASS $d ($v): $1"; P=$((P+1)); else echo "FAIL $d ($v): $1"; F=$((F+1)); fi; }
check "opens on the monitor of the mouse" 'WINDOW 1280,0 1280x720'
check "closes after the copy" 'WINDOW2 '
check "the picture is that monitor" 'PICTURE 1280x720'
check "only xde-shot stays, with the picture" 'RUNNING 0 1'
[ $F = 0 ] || tail -c 2500 <<<"$R"; echo "RESULT $d pass=$P fail=$F"
I
for d in "${D[@]}"; do podman run --rm --shm-size=512m -v "${DIST:-$TOP/dist}:/dist:ro" -v "$W:/w:ro" "${IMG[$d]}" bash /w/in.sh "$d" > "$W/$d.log" 2>&1 & done; wait
cat "$W"/*.log; ! grep -q '^FAIL' "$W"/*.log

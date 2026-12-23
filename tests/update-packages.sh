#!/usr/bin/env bash
# Real packages, real package managers: installs the packages of DIR_OLD on clean containers and lets
# xde-update bring them to the version in DIR_NEW, served from a local copy of update/.
# Usage: tests/update-packages.sh DIR_OLD DIR_NEW [distro...]   (dirs as packaging/build.sh fills dist/)
set -uo pipefail
TOP="$(cd "$(dirname "$0")/.." && pwd)"; OLD=$(realpath "$1"); NEW=$(realpath "$2"); shift 2
OUT=$(mktemp -d /tmp/xde-updpkg.XXXXXX); trap 'rm -rf "$OUT"' EXIT
declare -A IMG=([arch]=docker.io/library/archlinux:latest [debian13]=docker.io/library/debian:trixie
  [ubuntu2404]=docker.io/library/ubuntu:24.04 [fedora45]=registry.fedoraproject.org/fedora:45
  [tumbleweed]=registry.opensuse.org/opensuse/tumbleweed:latest)
D=("$@"); [ $# -gt 0 ] || D=(arch debian13 ubuntu2404 fedora45 tumbleweed)
ver(){ ls "$1"/xplora-de-*.tar.gz | sed 's/.*xplora-de-\(.*\)\.tar\.gz/\1/'; }
V0=$(ver "$OLD"); V1=$(ver "$NEW")
mkdir "$OUT/update"
{ echo "version=$V1"; echo date=2027-01-01; echo "new=Test"
  while read -r k f; do cp "$NEW/$f" "$OUT/update/"; echo "$k=$(sha256sum < "$NEW/$f" | cut -d' ' -f1) $(stat -c %s "$NEW/$f") $f"; done <<L
pacman xplora-de-$V1-1-x86_64.pkg.tar.zst
deb xplora-de_$V1-1_amd64.deb
rpm xplora-de-$V1-1.x86_64.rpm
appimage Xplora-DE-$V1-x86_64.AppImage
L
} > "$OUT/update/update.txt"
cat > "$OUT/in.sh" <<'I'
d=$1 V0=$2 V1=$3; P=0; F=0
check(){ if eval "$2"; then echo "PASS $d: $1"; P=$((P+1)); else echo "FAIL $d: $1"; F=$((F+1)); fi; }
export DEBIAN_FRONTEND=noninteractive
{ case $d in
arch) pacman -Syu --noconfirm python polkit dbus; pacman -U --noconfirm /old/xplora-de-$V0-1-x86_64.pkg.tar.zst ;;
debian*|ubuntu*) apt-get update; apt-get install -y --no-install-recommends python3 polkitd pkexec dbus; apt-get install -y --no-install-recommends /old/xplora-de_$V0-1_amd64.deb ;;
fedora*) dnf -y install python3 polkit dbus-daemon; dnf -y install /old/xplora-de-$V0-1.x86_64.rpm ;;
*) zypper -n --gpg-auto-import-keys ref; zypper -n in python3 polkit dbus-1 dbus-1-daemon; zypper -n in --allow-unsigned-rpm /old/xplora-de-$V0-1.x86_64.rpm ;;
esac; } >/tmp/in.log 2>&1 || tail -5 /tmp/in.log
have(){ case $d in arch) pacman -Q xplora-de | awk '{print $2}' ;; debian*|ubuntu*) dpkg-query -W -f '${Version}' xplora-de ;; *) rpm -q --qf '%{VERSION}-%{RELEASE}' xplora-de ;; esac; }
check "starts at $V0" "[ \$(have) = $V0-1 ]"
check "curl came along" "command -v curl >/dev/null"
( cd /srv/u && exec python3 -m http.server 8099 --bind 127.0.0.1 >/dev/null 2>&1 ) &
sleep 1
export XDE_UPDATE_GITHUB=http://127.0.0.1:8099/update XDE_UPDATE_GITLAB=http://127.0.0.1:8099/no
xde-update check > /tmp/o 2>&1; RC=$?; check "check sees $V1 for this kind of package: $(sed -n 's/^Installed: //p' /tmp/o)" "[ $RC = 10 ] && grep -q '$V1 is available' /tmp/o && ! grep -q '(source)' /tmp/o"
mkdir -p /run/dbus; dbus-daemon --system --fork >/dev/null 2>&1
(for p in /usr/lib/polkit-1/polkitd /usr/libexec/polkit-1/polkitd /usr/libexec/polkitd; do [ -x $p ] && exec $p --no-debug; done) >/dev/null 2>&1 & sleep 1.5
pkaction --action-id org.xplorade.update --verbose > /tmp/pa 2>&1
check "polkit knows the action, with its own message" "grep -q 'install the Xplora DE update' /tmp/pa && grep -q '/usr/lib/xde-update-root' /tmp/pa && grep -q 'implicit active:.*auth_admin' /tmp/pa"
xde-update install > /tmp/o 2>&1; RC=$?
check "xde-update installs it (exit $RC)" "[ $RC = 0 ] && grep -q '$V1 is installed' /tmp/o"; [ $RC = 0 ] || tail -15 /tmp/o
check "now at $V1" "[ \$(have) = $V1-1 ]"
xde-update check > /tmp/o 2>&1; RC=$?; check "and nothing newer after that" "[ $RC = 0 ] && grep -q 'newest version' /tmp/o"
case $d in debian*|ubuntu*) ;; *) # Debian and Ubuntu only have versions too old for us
check "Flameshot is there ($(QT_QPA_PLATFORM=offscreen flameshot --version 2>&1 | head -1))" "command -v flameshot >/dev/null" ;; esac
check "no leftovers" "[ -z \"\$(ls /var/tmp | grep xde-update)\" ]"
# the AppImage replaces its own file
cp /old/Xplora-DE-$V0-x86_64.AppImage /tmp/X.AppImage; cd /tmp && ./X.AppImage --appimage-extract >/dev/null 2>&1
APPIMAGE=/tmp/X.AppImage /tmp/squashfs-root/usr/bin/xde-update install > /tmp/o 2>&1
check "AppImage updated in place" "grep -q \"^appimage=\$(sha256sum < /tmp/X.AppImage | cut -d' ' -f1) \" /srv/u/update/update.txt && [ -x /tmp/X.AppImage ]"
echo "RESULT $d pass=$P fail=$F"
I
for d in "${D[@]}"; do
  podman run --rm -v "$OLD:/old:ro" -v "$OUT:/srv/u:ro" "${IMG[$d]}" bash /srv/u/in.sh "$d" "$V0" "$V1" > "$OUT/$d.log" 2>&1 &
done
wait
cat "$OUT"/*.log; ! grep -q '^FAIL' "$OUT"/*.log

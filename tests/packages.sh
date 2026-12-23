#!/usr/bin/env bash
# Installs the files in dist/ on clean containers of each distro and checks that
#  - no file of the package belongs to any package in the distro's repositories
#  - the package manager installs it with only official dependencies
#  - nothing of ours lands in the system library path (ldconfig)
#  - the session starts headless (xde + xde-bar) and draws a desktop (grim picture)
#  - the lock screen PAM file accepts the right password and refuses a wrong one
#  - removing it leaves /usr, /etc and /var as they were
#  - the AppImage runs on the same distros (extracted: containers have no FUSE)
# Usage: tests/packages.sh [distro...]   (default: all). Pictures go to tests/out/pkg/.
set -uo pipefail
TOP="$(cd "$(dirname "$0")/.." && pwd)"
DIST="$TOP/dist"; OUT="$TOP/tests/out/pkg"; mkdir -p "$OUT"
declare -A IMG=(
  [arch]=docker.io/library/archlinux:latest
  [debian13]=docker.io/library/debian:trixie
  [ubuntu2404]=docker.io/library/ubuntu:24.04
  [ubuntu2604]=docker.io/library/ubuntu:26.04
  [fedora45]=registry.fedoraproject.org/fedora:45
  [fedora44]=registry.fedoraproject.org/fedora:44
  [tumbleweed]=registry.opensuse.org/opensuse/tumbleweed:latest
)
ALL=(arch debian13 ubuntu2404 ubuntu2604 fedora45 fedora44 tumbleweed)
[ $# -gt 0 ] && ALL=("$@")

cat > "$OUT/inside.sh" <<'INSIDE'
#!/bin/bash
# runs as root in the container; $1 = distro id, /d = dist (read only), /o = output
D=$1; PASS=0; FAIL=0
ok(){ echo "PASS $D: $1"; PASS=$((PASS+1)); }
bad(){ echo "FAIL $D: $1"; FAIL=$((FAIL+1)); }
check(){ if eval "$2"; then ok "$1"; else bad "$1"; fi; }
V=$(ls /d/xplora-de-*.tar.gz | sed 's/.*xplora-de-\(.*\)\.tar\.gz/\1/')
case $D in
  arch) FAM=arch; PKG=/d/xplora-de-$V-1-x86_64.pkg.tar.zst ;;
  debian*|ubuntu*) FAM=deb; PKG=/d/xplora-de_$V-1_amd64.deb ;;
  fedora*) FAM=dnf; PKG=/d/xplora-de-$V-1.x86_64.rpm ;;
  tumbleweed) FAM=zypp; PKG=/d/xplora-de-$V-1.x86_64.rpm ;;
esac
# our files (no directories)
case $FAM in
  arch) FILES=$(bsdtar -tf $PKG 2>/dev/null | grep -v '/$' | grep -v '^\.' | sed 's|^|/|') ;;
  deb)  FILES=$(dpkg-deb -c $PKG | awk '$1 !~ /^d/ {print $6}' | sed 's|^\./|/|') ;;
  *)    FILES=$(rpm -qlp $PKG 2>/dev/null) ;;
esac
q(){ "$@" >/tmp/q.log 2>&1; }
# ---- tools the test needs (not the package's dependencies)
case $FAM in
  arch) q pacman -Syu --noconfirm --needed grim libarchive procps-ng util-linux gcc pam ;;
  deb)  export DEBIAN_FRONTEND=noninteractive; q apt-get update; q apt-get install -y --no-install-recommends grim pamtester procps apt-file passwd ;;
  dnf)  q dnf -y install grim pamtester procps-ng shadow-utils util-linux findutils ;;
  zypp) q zypper -n --gpg-auto-import-keys ref; q zypper -n in grim procps shadow util-linux findutils gcc pam-devel systemd pam-config   # systemd + pam-config: on every real install, missing only in the container image ;;
esac
snap(){ find /usr /etc /var/lib/xplora-de /var/cache/xde-greeter -xdev 2>/dev/null | grep -vE '^/etc/(ld\.so\.cache|pacman\.d/gnupg)|^/usr/share/(info/dir|mime)|^/usr/lib/sysimage/rpm|^/var/lib/(dpkg|apt|rpm)' | sort; }
# ---- 1. conflicts with anything in the distro's repositories
case $FAM in
  arch) q pacman -Fy; C=$(for f in $FILES; do pacman -Fq "$f" 2>/dev/null; done | sort -u) ;;
  deb)  q apt-file update; C=$(for f in $FILES; do apt-file search -F -l "$f" 2>/dev/null; done | sort -u) ;;
  dnf)  C=$(dnf -q repoquery --whatprovides $FILES 2>/dev/null | sort -u) ;;
  zypp) C=$(for f in $FILES; do zypper -q se --provides --match-exact "$f" 2>/dev/null | awk -F'|' '/^[ v]?i?\s*\|/ && NR>2 {print $2}'; done | sort -u | sed '/^\s*$/d') ;;
esac
case $FAM in
  arch) K=$(pacman -Fq /usr/bin/grim 2>/dev/null) ;;
  deb)  K=$(apt-file search -F -l /usr/bin/grim 2>/dev/null) ;;
  dnf)  K=$(dnf -q repoquery --whatprovides /usr/bin/grim 2>/dev/null) ;;
  zypp) K=$(zypper -q se --provides --match-exact /usr/bin/grim 2>/dev/null | grep -w grim) ;;
esac
check "repository file lookup works (finds grim's own /usr/bin/grim)" "[ -n \"\$K\" ]"
check "no file of ours is in any $D repository package (${#FILES} chars checked) ${C:+[clash: $C]}" "[ -z \"\$C\" ]"
# ---- 2. install
DEPS_BEFORE=$(case $FAM in arch) pacman -Qq;; deb) dpkg-query -W -f '${Package}\n';; *) rpm -qa --qf '%{NAME}\n';; esac | sort)
snap >/tmp/before
case $FAM in
  arch) check "pacman -U installs" "pacman -U --noconfirm $PKG >/tmp/in.log 2>&1" ;;
  deb)  check "apt install ./deb installs" "apt-get install -y $PKG >/tmp/in.log 2>&1" ;;
  dnf)  check "dnf install ./rpm installs" "dnf -y install $PKG >/tmp/in.log 2>&1" ;;
  zypp) check "zypper install ./rpm installs" "zypper -n in --allow-unsigned-rpm $PKG >/tmp/in.log 2>&1" ;;
esac
[ $FAIL = 0 ] || tail -20 /tmp/in.log
NEW=$(comm -13 <(echo "$DEPS_BEFORE") <(case $FAM in arch) pacman -Qq;; deb) dpkg-query -W -f '${Package}\n';; *) rpm -qa --qf '%{NAME}\n';; esac | sort) | grep -vx xplora-de | tr '\n' ' ')
echo "INFO $D: pulled in $(wc -w <<<"$NEW") packages from the official repos"
echo "$NEW" > /o/$D-deps.txt
check "no xplora-de library in the system library path" "! ldconfig -p | grep -q xplora-de"
check "no wlroots added to the system library path" "[ \"$FAM\" = arch ] || ! ldconfig -p | grep -q libwlroots"
miss=$(for f in /usr/bin/xde* /usr/lib/xde-* /usr/lib/xplora-de/lib/*; do [ -f "$f" ] && ldd "$f" 2>/dev/null | grep 'not found'; done | sort -u)
check "every program finds all its libraries ${miss:+[$miss]}" "[ -z \"\$miss\" ]"
check "a font came along, so there is text ($(fc-match -f %{family} sans-serif))" "fc-list | grep -q ."
case $FAM in deb) ;; *) check "Flameshot 14 or later came along ($(QT_QPA_PLATFORM=offscreen flameshot --version 2>&1 | head -1))" "flameshot --version 2>/dev/null | grep -qE 'v(1[4-9]|[2-9][0-9])'" ;; esac
check "lock screen PAM file installed" "[ -f /etc/pam.d/xde-lock ]"
check "/var/lib/xplora-de/users is 1777" "[ \"\$(stat -c %a /var/lib/xplora-de/users)\" = 1777 ]"
# ---- 3. session headless, as a normal user
useradd -m tester 2>/dev/null; echo 'tester:Xde-test-pw1' | chpasswd
cat > /tmp/run.sh <<'RUN'
export XDG_RUNTIME_DIR=/tmp/rt-tester; mkdir -p -m 700 $XDG_RUNTIME_DIR
export WLR_BACKENDS=headless WLR_RENDERER=pixman WLR_LIBINPUT_NO_DEVICES=1 XDE_HEADLESS_SIZE=1280x720
unset DBUS_SESSION_BUS_ADDRESS WAYLAND_DISPLAY DISPLAY
cmd=${1:-xplora-de-session}
timeout 12 $cmd >/tmp/sess-tester.log 2>&1 &
for i in $(seq 80); do [ -S $XDG_RUNTIME_DIR/wayland-0 ] && break; sleep 0.1; done
sleep 4
pgrep -x xde >/dev/null && echo XDE_UP; pgrep -x xde-bar >/dev/null && echo BAR_UP
WAYLAND_DISPLAY=wayland-0 grim /tmp/shot-$2.png && echo SHOT_OK
wait
RUN
chmod 755 /tmp/run.sh
R=$(su tester -s /bin/bash -c "/tmp/run.sh xplora-de-session pkg" 2>&1)
check "session starts the compositor" "grep -q XDE_UP <<<\"\$R\""
check "session starts the taskbar" "grep -q BAR_UP <<<\"\$R\""
check "desktop is drawn (grim screenshot)" "grep -q SHOT_OK <<<\"\$R\" && [ \$(stat -c %s /tmp/shot-pkg.png) -gt 5000 ]"
cp /tmp/shot-pkg.png /o/$D-pkg.png 2>/dev/null; cp /tmp/sess-tester.log /o/$D-sess.log 2>/dev/null
# ---- 4. PAM: what xde-lock does, as the user it runs as
if command -v pamtester >/dev/null; then PT='pamtester $S tester authenticate acct_mgmt'
else gcc -o /usr/local/bin/pamcheck /o/pamcheck.c -lpam && PT='pamcheck $S tester'; fi
pt(){ local cmd=${PT/\$S/$1}; su tester -s /bin/sh -c "echo $2 | $cmd" >/dev/null 2>&1; }
check "lock screen accepts the right password" "pt xde-lock Xde-test-pw1"
check "lock screen refuses a wrong password" "! pt xde-lock wrong"
check "login stack (AppImage fallback) accepts the password" "pt login Xde-test-pw1"
# ---- 5. remove
case $FAM in
  arch) check "pacman -Rns removes" "pacman -Rns --noconfirm xplora-de >/tmp/rm.log 2>&1" ;;
  deb)  check "apt purge + autoremove removes" "apt-get purge -y xplora-de >/tmp/rm.log 2>&1 && apt-get autoremove --purge -y >>/tmp/rm.log 2>&1" ;;
  dnf)  check "dnf remove removes" "dnf -y remove xplora-de >/tmp/rm.log 2>&1" ;;
  zypp) check "zypper rm --clean-deps removes" "zypper -n rm --clean-deps xplora-de >/tmp/rm.log 2>&1" ;;
esac
snap >/tmp/after
LEFT=$(comm -13 /tmp/before /tmp/after | grep -iE 'xde|xplora' | head -5)
check "nothing of Xplora DE left behind ${LEFT:+[$LEFT]}" "[ -z \"\$LEFT\" ]"
GONE=$(comm -23 /tmp/before /tmp/after | head -5)
check "no file that was there before is gone ${GONE:+[$GONE]}" "[ -z \"\$GONE\" ]"
# ---- 6. AppImage on the same system (its own libraries, nothing installed)
AI=$(ls /d/Xplora-DE-*.AppImage)
cd /tmp && "$AI" --appimage-extract >/dev/null 2>&1 && chmod -R a+rX /tmp/squashfs-root
case $FAM in   # what a desktop already has: GPU libs, libinput, PipeWire client, fonts
  arch) q pacman -S --noconfirm --needed mesa libinput libpipewire fontconfig harfbuzz libxcb ttf-dejavu ;;
  deb)  q apt-get install -y --no-install-recommends libegl1 libgles2 libgbm1 libinput10 libpipewire-0.3-0t64 fontconfig libharfbuzz0b libxcb1 fonts-dejavu-core ;;
  dnf)  q dnf -y install mesa-libEGL mesa-libgbm libglvnd-gles libinput pipewire-libs fontconfig harfbuzz libxcb dejavu-sans-fonts ;;
  zypp) q zypper -n in Mesa-libEGL1 libgbm1 Mesa-libGLESv2-2 libinput10 libpipewire-0_3-0 fontconfig libharfbuzz0 libxcb1 dejavu-fonts ;;
esac
miss=$(for f in /tmp/squashfs-root/usr/bin/xde* /tmp/squashfs-root/usr/lib/xde-* /tmp/squashfs-root/usr/lib/xplora-de/lib/*; do ldd "$f" 2>/dev/null | grep 'not found'; done | sort -u)
check "AppImage finds all its libraries ${miss:+[$miss]}" "[ -z \"\$miss\" ]"
R=$(su tester -s /bin/bash -c "/tmp/run.sh /tmp/squashfs-root/AppRun appimage" 2>&1)
echo "$R" > /o/$D-appimage-run.txt
check "AppImage starts compositor + taskbar" "grep -q XDE_UP <<<\"\$R\" && grep -q BAR_UP <<<\"\$R\""
check "AppImage desktop is drawn" "grep -q SHOT_OK <<<\"\$R\" && [ \$(stat -c %s /tmp/shot-appimage.png) -gt 5000 ]"
cp /tmp/shot-appimage.png /o/$D-appimage.png 2>/dev/null; cp /tmp/sess-tester.log /o/$D-appimage-sess.log 2>/dev/null
echo "RESULT $D pass=$PASS fail=$FAIL"
INSIDE
chmod 755 "$OUT/inside.sh"; cp "$TOP/tests/tools/pamcheck.c" "$OUT/"

for d in "${ALL[@]}"; do
  echo "=== $d (${IMG[$d]})"
  podman run --rm -v "$DIST:/d:ro,Z" -v "$OUT:/o:Z" "${IMG[$d]}" bash /o/inside.sh "$d" 2>&1 | tee "$OUT/$d.log" | grep -E '^(PASS|FAIL|SKIP|INFO|RESULT)'
done

#!/bin/bash
# 4.1 (run as container root): package builds, files land where DMs/portals look,
# nothing global for KDE, pacman -R leaves /usr and /etc exactly as before.
. /proj/tests/lib.sh
rm -f /etc/pam.d/xde-lock; W=/tmp/pkgw; rm -rf $W; cp -r /proj/packaging $W; sed -i 's#"$startdir/.."#/proj#' $W/PKGBUILD; chown -R tester $W
check "makepkg builds" "runuser -u tester -- env HOME=/tmp BUILDDIR=/tmp/pkgw/b sh -c 'cd $W && makepkg -f --nodeps' >/tmp/mk.log 2>&1"
P=$(ls $W/xplora-de-*.pkg.tar.zst | grep -v debug); L=$(bsdtar -tf "$P" 2>/dev/null)
check "session file" "grep -qx 'usr/share/wayland-sessions/xplora-de.desktop' <<<\"\$L\""
check "session script" "grep -qx 'usr/bin/xplora-de-session' <<<\"\$L\""
check "portal conf named for XploraDE" "grep -qx 'usr/share/xdg-desktop-portal/xplorade-portals.conf' <<<\"\$L\""
check "no KDE or global files" "! grep -E 'plasma|kde|autostart|/portals.conf\$' <<<\"\$L\" | grep -q ."
check "settings hidden in KDE" "bsdtar -xOf $P usr/share/applications/xde-settings.desktop | grep -q 'OnlyShowIn=XploraDE;'"
check "password window and default apps list" "grep -qx 'usr/lib/xde-auth' <<<\"\$L\" && grep -qx 'usr/share/applications/xplorade-mimeapps.list' <<<\"\$L\""
check "portal only in XploraDE" "bsdtar -xOf $P usr/share/xdg-desktop-portal/portals/xde.portal | grep -q 'UseIn=XploraDE'"
snap(){ find /usr /etc -xdev 2>/dev/null | grep -v '^/etc/pacman.d/gnupg' | sort; }
snap >/tmp/before
check "pacman -U" "pacman -U --noconfirm --nodeps $P >/tmp/pu.log 2>&1"
check "binaries installed" "[ -x /usr/bin/xde-greeter ] && [ -f /usr/share/xplora-de/greetd/config.toml ] && [ -x /usr/bin/xde ] && [ -x /usr/lib/xde-portal ] && [ -x /usr/bin/xplora-de-session ]"
mkdir -p /tmp/rt && chmod 700 /tmp/rt
( export XDG_RUNTIME_DIR=/tmp/rt XDE_HEADLESS_SIZE=1280x720; unset DBUS_SESSION_BUS_ADDRESS; timeout 6 xplora-de-session >/tmp/sess.log 2>&1 ) &
sleep 3
check "session starts xde + bar" "pgrep -x xde >/dev/null && pgrep -x xde-bar >/dev/null"
check "session env XploraDE" "tr '\\0' '\\n' </proc/$(pgrep -x xde | head -1)/environ | grep -qx XDG_CURRENT_DESKTOP=XploraDE"
check "own D-Bus started on bare TTY" "pgrep -x dbus-daemon >/dev/null || pgrep -f dbus-broker >/dev/null"
wait
check "pacman -R" "pacman -R --noconfirm xplora-de >/tmp/pr.log 2>&1"
snap >/tmp/after
check "removal leaves nothing" "diff /tmp/before /tmp/after"
summary

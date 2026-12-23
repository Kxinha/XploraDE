# Built by packaging/build.sh (rpmbuild -bb). The programs inside come from the
# same Ubuntu 24.04 build as the .deb and the AppImage (Source1 = installed tree),
# so one rpm serves Fedora and openSUSE alike. No %%{?dist}.
%global debug_package %{nil}
%global __brp_strip %{nil}
%global __brp_mangle_shebangs %{nil}
# the private libraries in /usr/lib/xplora-de/lib are Xplora DE's alone: never offer
# them to other packages, never ask the distro for them
%global __provides_exclude_from ^/usr/lib/xplora-de/.*$
%global __requires_exclude ^(libwlroots-0\\.20|libwayland-(server|client|cursor)|libdrm|libxkbcommon|libpixman-1|libdisplay-info|libliftoff|libfcft|libjpeg)\\.so.*$

Name:           xplora-de
Version:        @VERSION@
Release:        1
Summary:        Lightweight pure Wayland desktop with the look of KDE Breeze
License:        MIT
URL:            https://github.com/Kxinha/XploraDE
Source0:        %{name}-%{version}.tar.gz
Source1:        %{name}-%{version}-stage.tar
ExclusiveArch:  x86_64
Requires:       xkeyboard-config
Requires:       (dbus or dbus-1)
Requires:       fontconfig
Requires:       curl
# the Print key. It takes the picture through the portal
Requires:       flameshot >= 14
# openSUSE keeps the Wayland half of Qt apart and its Flameshot does not ask for it
Requires:       (qt6-wayland if libQt6Gui6)
Requires:       xdg-desktop-portal
# nothing is bundled: without any font the desktop has no text
Requires:       (google-noto-sans-fonts or font(:lang=en))
Recommends:     xorg-x11-server-Xwayland
Recommends:     xwayland
Recommends:     papirus-icon-theme
Recommends:     google-noto-sans-fonts
Recommends:     foot
Recommends:     polkit
Suggests:       greetd
Suggests:       wl-clipboard
Suggests:       NetworkManager
Suggests:       bluez

%description
Xplora DE is a small Wayland desktop written in C on wlroots with the look
of KDE Breeze: taskbar, application menu, snap layouts, Alt+Tab, quick
settings, notifications, clipboard history and a lock screen, in about 18 MB.
It is a new session on the login screen; the desktop you use today stays as it is.

%prep
%setup -q

%build

%install
mkdir -p %{buildroot}
tar -xf %{SOURCE1} -C %{buildroot}

%post
# photos and lock pictures each user shares with the login screen (sticky, like /tmp)
mkdir -p /var/lib/xplora-de/users && chmod 1777 /var/lib/xplora-de/users
if id greeter >/dev/null 2>&1; then chown greeter:greeter /var/cache/xde-greeter 2>/dev/null || :; fi
:

%preun
if [ "$1" = 0 ]; then
  rm -f /var/cache/xde-greeter/state /var/lib/xplora-de/users/*.face /var/lib/xplora-de/users/*.lock /var/lib/xplora-de/users/*.theme
fi
:

%files
/usr/share/licenses/xplora-de
%config(noreplace) /etc/pam.d/xde-lock
/usr/bin/xde
/usr/bin/xde-*
/usr/bin/xplora-de-session
/usr/lib/xde-*
/usr/lib/xplora-de
/usr/share/xplora-de
/usr/share/applications/xde-settings.desktop
/usr/share/polkit-1/actions/org.xplorade.update.policy
/usr/share/applications/xplorade-mimeapps.list
/usr/share/wayland-sessions/xplora-de.desktop
/usr/share/dbus-1/services/org.freedesktop.impl.portal.desktop.xde.service
/usr/share/xdg-desktop-portal/portals/xde.portal
/usr/share/xdg-desktop-portal/xplorade-portals.conf
%dir %attr(0700,root,root) /var/cache/xde-greeter
%dir /var/lib/xplora-de
%dir %attr(1777,root,root) /var/lib/xplora-de/users

%changelog
* Wed Dec 23 2026 Kxinha <110578985+Kxinha@users.noreply.github.com> - 0.8.1-1
- Flameshot is the screenshot tool and comes with the desktop
- Screenshots of turned monitors are upright

* Wed Dec 23 2026 Kxinha <110578985+Kxinha@users.noreply.github.com> - 0.8.0-1
- The look of KDE Breeze, session services, virtual desktops, night light
- Snap on every screen, magnet, updates from Settings

* Sun Dec 13 2026 Kxinha <110578985+Kxinha@users.noreply.github.com> - 0.7.1-1
- Packages for Debian, Ubuntu, Fedora, openSUSE and an AppImage
- Lock screen PAM file that works on every distro

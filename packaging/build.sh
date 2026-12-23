#!/usr/bin/env bash
# Builds the release files into dist/
#
#   xplora-de-V.tar.gz                  source
#   xplora-de-V-1-x86_64.pkg.tar.zst    Arch, Manjaro, EndeavourOS, CachyOS (pacman -U), built on Arch
#                                       against the distro's own wlroots0.20
#   xplora-de_V-1_amd64.deb             Debian 13+, Ubuntu 24.04+, Mint 22+, Pop!_OS 24.04+ (apt install ./)
#   xplora-de-V-1.x86_64.rpm            Fedora 41+, openSUSE Tumbleweed/Slowroll (dnf / zypper)
#   Xplora-DE-V-x86_64.AppImage         any distro with glibc 2.39+
#   SHA256SUMS
#
# deb, rpm and AppImage carry one build made in an ubuntu:24.04 container. Libraries
# those distros ship too old or not at all (wlroots 0.20 and its stack, fcft) are
# built from pinned upstream sources and kept private in /usr/lib/xplora-de/lib.
# Nothing needs root. Needs podman, bsdtar, dpkg-deb, rpmbuild, curl, git.
set -euo pipefail
TOP="$(cd "$(dirname "$0")/.." && pwd)"
VERSION=$(sed -n "1s/.*version: '\([^']*\)'.*/\1/p" "$TOP/meson.build")
REL=1
URL="https://github.com/Kxinha/XploraDE"
PACKAGER="Kxinha <110578985+Kxinha@users.noreply.github.com>"
SUMMARY="Lightweight pure Wayland desktop with the look of KDE Breeze"
DIST="$TOP/dist"
SRC="${XDE_DEPS_CACHE:-$HOME/.cache/xde-pkg/src}"
UBUNTU=docker.io/library/ubuntu:24.04
ARCH=docker.io/library/archlinux:latest
RUNTIME_SHA=617aa77314d57c8b8e4fae9c3f0b35af7b30d5529cb69e98f64f92510ed98a46   # type2-runtime continuous, 2026-10-19
msg() { printf '\033[1;32m==>\033[0m %s\n' "$*"; }
die() { printf '\033[1;31mxx\033[0m %s\n' "$*" >&2; exit 1; }

[ -n "$VERSION" ] || die "no version in meson.build"
grep -q "^pkgver=$VERSION\$" "$TOP/packaging/PKGBUILD" || die "PKGBUILD pkgver is not $VERSION"
grep -q "Kxinha.*- $VERSION-1\$" "$TOP/packaging/xplora-de.spec" || die "xplora-de.spec has no changelog for $VERSION"
for t in podman bsdtar dpkg-deb rpmbuild curl git; do command -v $t >/dev/null || die "$t not found"; done
if [ -n "$(git -C "$TOP" status --porcelain --untracked-files=no)" ] && [ "${ALLOW_DIRTY:-0}" != 1 ]; then
  die "uncommitted changes: commit first (or ALLOW_DIRTY=1 for a test build of HEAD)"
fi

# ---------------------------------------------------------------- pinned sources
# tarballs: sha256 (the same files and sums Arch Linux builds from); git: exact commits of the release tags
mkdir -p "$SRC"
fetch() { # url file sha256
  if [ ! -s "$SRC/$2" ]; then curl -fsSL -o "$SRC/$2.part" "$1" && mv "$SRC/$2.part" "$SRC/$2"; fi
  echo "$3  $SRC/$2" | sha256sum -c --quiet - || die "checksum mismatch: $2"
}
gitpin() { # url dir commit
  if [ ! -d "$SRC/$2/.git" ]; then git init -q "$SRC/$2"; fi
  if [ "$(git -C "$SRC/$2" rev-parse HEAD 2>/dev/null)" != "$3" ]; then
    git -C "$SRC/$2" fetch -q --depth 1 "$1" "$3" && git -C "$SRC/$2" checkout -q FETCH_HEAD
  fi
  [ "$(git -C "$SRC/$2" rev-parse HEAD)" = "$3" ] || die "wrong commit in $2"
}
fetch https://gitlab.freedesktop.org/wayland/wayland/-/releases/1.26.0/downloads/wayland-1.26.0.tar.xz \
  wayland-1.26.0.tar.xz 64176eaa46e4969903e286f8e5ef8331affc17fdf03ac9b58381d2b23162b7a3
fetch https://gitlab.freedesktop.org/wayland/wayland-protocols/-/releases/1.50/downloads/wayland-protocols-1.50.tar.xz \
  wayland-protocols-1.50.tar.xz 4460c20cfcf68b994a5ee206ed15fc19ad312f16c96075186e83b0e3f4aa48a5
fetch https://dri.freedesktop.org/libdrm/libdrm-2.4.134.tar.xz \
  libdrm-2.4.134.tar.xz ac5e74d157830eb8bee44c6a6bf3ad49774ef0dd2a72bdad74a8f20308b52a95
fetch https://www.x.org/releases/individual/lib/pixman-0.46.4.tar.xz \
  pixman-0.46.4.tar.xz a098c33924754ad43f981b740f6d576c70f9ed1006e12221b1845431ebce1239
fetch https://gitlab.freedesktop.org/emersion/libdisplay-info/-/releases/0.3.0/downloads/libdisplay-info-0.3.0.tar.xz \
  libdisplay-info-0.3.0.tar.xz 6ae77cd937f9cf7d1321d35c116062c4911e8447010a6a713ac4286f7a9d5987
fetch https://codeberg.org/dnkl/tllist/archive/1.1.0.tar.gz \
  tllist-1.1.0.tar.gz 0e7b7094a02550dd80b7243bcffc3671550b0f1d8ba625e4dff52517827d5d23
# Ubuntu 24.04's meson (1.3) is older than libxkbcommon needs: the official wheel from PyPI
fetch https://files.pythonhosted.org/packages/py3/m/meson/meson-1.12.1-py3-none-any.whl \
  meson-1.12.1-py3-none-any.whl 930bc7542cbd9f57009e182fd014eba48cf1a0180a7b9006d2d32d8f168d8b02
gitpin https://gitlab.freedesktop.org/wlroots/wlroots.git wlroots d783533489e1f75d6886c2ab5c5960090ef268f8          # 0.20.2
gitpin https://codeberg.org/dnkl/fcft.git fcft 38de2ae450df667ac71ba4811fe535aa1954a217                             # 3.3.3
gitpin https://github.com/xkbcommon/libxkbcommon.git libxkbcommon 0d62b9dd1598fae61c7432501ee038446a4f9cf8         # 1.13.3
gitpin https://gitlab.freedesktop.org/emersion/libliftoff.git libliftoff 8b08dc1c14fd019cc90ddabe34ad16596b0691f4   # 0.5.0
gitpin https://github.com/memononen/nanosvg.git nanosvg 9da543e8329fdd81b64eb48742d8ccb09377aed1                   # as Arch
msg "sources   verified"

WORK=$(mktemp -d /tmp/xde-build.XXXXXX)
trap 'podman unshare rm -rf "$WORK"' EXIT
export SOURCE_DATE_EPOCH=$(git -C "$TOP" log -1 --format=%ct)
rm -rf "$DIST"; mkdir -p "$DIST"
SRCNAME="xplora-de-$VERSION"
git -C "$TOP" archive --format=tar.gz --prefix="$SRCNAME/" -o "$DIST/$SRCNAME.tar.gz" HEAD
msg "source    $SRCNAME.tar.gz"

# ---------------------------------------------------------------- compile (ubuntu 24.04)
mkdir -p "$WORK/w/deps"
git -C "$TOP" archive --format=tar.gz --prefix=src/ -o "$WORK/w/src.tar.gz" HEAD
cp "$SRC"/*.tar.* "$SRC"/*.whl "$WORK/w/deps/"
for d in wlroots fcft libxkbcommon libliftoff nanosvg; do git -C "$SRC/$d" archive --prefix="$d/" HEAD | tar -x -C "$WORK/w/deps"; done
podman run --rm -e SOURCE_DATE_EPOCH -v "$WORK/w:/w:Z" "$UBUNTU" \
  bash -c 'tar -xzf /w/src.tar.gz -C /tmp src/packaging/in-container.sh && bash /tmp/src/packaging/in-container.sh' \
  > "$WORK/container.log" 2>&1 || { tail -40 "$WORK/container.log"; die "ubuntu build failed"; }
STAGE="$WORK/w/stage"
DEB_DEPENDS=$(cat "$WORK/w/deb-depends")
GLIBC_MIN=$(cat "$WORK/w/glibc-min")
msg "compiled  on ubuntu 24.04, needs glibc $GLIBC_MIN, private libs: $(tr '\n' ' ' < "$WORK/w/private-libs.txt")"

# ---------------------------------------------------------------- pacman (native Arch build)
mkdir -p "$WORK/arch"
git -C "$TOP" archive --format=tar --prefix=xde/ HEAD | tar -x -C "$WORK/arch"
podman run --rm -e SOURCE_DATE_EPOCH -v "$WORK/arch:/b:Z" "$ARCH" bash -c '
  set -e
  pacman -Syu --noconfirm --needed base-devel meson ninja wayland-protocols tllist wlroots0.20 wayland pixman libxkbcommon \
    fcft fontconfig libdrm libpng libjpeg-turbo systemd-libs libpipewire pam dbus nanosvg papirus-icon-theme >/dev/null
  useradd -m b; chown -R b /b
  cd /b/xde/packaging && su b -c "PKGDEST=/b makepkg --nodeps -f >/b/makepkg.log 2>&1"' \
  > "$WORK/arch.log" 2>&1 || { tail -30 "$WORK/arch.log" "$WORK/arch/makepkg.log" 2>/dev/null; die "arch build failed"; }
cp "$WORK/arch/xplora-de-$VERSION-$REL-x86_64.pkg.tar.zst" "$DIST/"
msg "arch      xplora-de-$VERSION-$REL-x86_64.pkg.tar.zst"

# ---------------------------------------------------------------- deb
root="$WORK/deb"; cp -a "$STAGE" "$root"
mkdir -p "$root/usr/share/doc/xplora-de"
cat "$TOP/LICENSE" > "$root/usr/share/doc/xplora-de/copyright"
size=$(du -ks "$root" | cut -f1)
mkdir -p "$root/DEBIAN"
cat > "$root/DEBIAN/control" <<CONTROL
Package: xplora-de
Version: $VERSION-$REL
Section: x11
Priority: optional
Architecture: amd64
Depends: $DEB_DEPENDS, xkb-data, dbus, curl
Recommends: xwayland, papirus-icon-theme, fonts-noto-core, xdg-desktop-portal, foot, polkitd, flameshot (>= 14)
Suggests: greetd, wl-clipboard, network-manager, bluez
Maintainer: $PACKAGER
Installed-Size: $size
Homepage: $URL
Description: $SUMMARY
 Xplora DE is a small Wayland desktop written in C on wlroots with the look
 of KDE Breeze: taskbar, application menu, snap layouts, Alt+Tab, quick
 settings, notifications, clipboard history and a lock screen, in about 18 MB.
 It is a new session on the login screen; the desktop you use today stays as it is.
CONTROL
echo /etc/pam.d/xde-lock > "$root/DEBIAN/conffiles"
install -m755 "$TOP/packaging/deb/postinst" "$TOP/packaging/deb/prerm" "$TOP/packaging/deb/postrm" "$root/DEBIAN/"
( cd "$root" && find usr etc -type f -print0 | sort -z | xargs -0 md5sum > DEBIAN/md5sums )
find "$root" -exec touch -h -d "@$SOURCE_DATE_EPOCH" {} +
dpkg-deb --root-owner-group -Zxz --build "$root" "$DIST/xplora-de_${VERSION}-${REL}_amd64.deb" >/dev/null
msg "deb       xplora-de_${VERSION}-${REL}_amd64.deb  (Depends: $DEB_DEPENDS)"

# ---------------------------------------------------------------- rpm
topdir="$WORK/rpm"; mkdir -p "$topdir/SOURCES" "$topdir/SPECS"
cp "$DIST/$SRCNAME.tar.gz" "$topdir/SOURCES/"
tar --sort=name --mtime="@$SOURCE_DATE_EPOCH" --owner=0 --group=0 --numeric-owner -C "$STAGE" \
  -cf "$topdir/SOURCES/xplora-de-$VERSION-stage.tar" usr etc var
sed "s/@VERSION@/$VERSION/" "$TOP/packaging/xplora-de.spec" > "$topdir/SPECS/xplora-de.spec"
rpmbuild --quiet --nodeps --define "_topdir $topdir" --define "_buildhost xplora-de-build" \
  --define "_rpmformat 4" --define "_binary_payload w9.xzdio" \
  --define "use_source_date_epoch_as_buildtime 1" --define "clamp_mtime_to_source_date_epoch 1" \
  -bb "$topdir/SPECS/xplora-de.spec" > "$WORK/rpmbuild.log" 2>&1 || { cat "$WORK/rpmbuild.log"; die "rpmbuild failed"; }
cp "$(find "$topdir/RPMS" -name "xplora-de-$VERSION-$REL.x86_64.rpm")" "$DIST/"
msg "rpm       xplora-de-$VERSION-$REL.x86_64.rpm"

# ---------------------------------------------------------------- AppImage
RT="$WORK/runtime-x86_64"
curl -fsSL -o "$RT" https://github.com/AppImage/type2-runtime/releases/download/continuous/runtime-x86_64
echo "$RUNTIME_SHA  $RT" | sha256sum -c --quiet - || die "AppImage runtime checksum changed, check the type2-runtime release"
AI="$DIST/Xplora-DE-$VERSION-x86_64.AppImage"
cat "$RT" "$WORK/w/AppDir.squashfs" > "$AI"
chmod 755 "$AI"
msg "appimage  $(basename "$AI")  ($(wc -l < "$WORK/w/appimage-libs.txt") libraries bundled)"

cp "$WORK/container.log" "$WORK/w/shlibdeps.log" "$DIST/" 2>/dev/null && mkdir -p "$TOP/packaging/out" &&
  mv "$DIST/container.log" "$DIST/shlibdeps.log" "$TOP/packaging/out/"
( cd "$DIST" && sha256sum -- * > "$WORK/SHA256SUMS" && mv "$WORK/SHA256SUMS" SHA256SUMS )
msg "sums      SHA256SUMS"
ls -la "$DIST"

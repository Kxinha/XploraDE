#!/bin/bash
# Runs inside ubuntu:24.04 (glibc 2.39: the oldest base Xplora DE supports, so one
# build runs on every newer distro). Called by packaging/build.sh with
#   /w/src.tar.gz   this repo (git archive)
#   /w/deps/        pinned sources of the libraries distros ship too old or not at all
# Leaves /w/stage (make install tree), /w/deb-depends, /w/glibc-min and /w/AppDir.squashfs.
#
# Private libraries: wlroots 0.20, wayland 1.26, libdrm, xkbcommon, pixman,
# libdisplay-info, libliftoff, fcft (+ libjpeg, its soname differs between distros)
# go to /usr/lib/xplora-de/lib and are found only through the RUNPATH of Xplora DE's
# own programs. Nothing lands in the system library path, nothing replaces a distro
# library, and programs started from the desktop never see these copies.
set -euo pipefail
export DEBIAN_FRONTEND=noninteractive
printf 'Acquire::ForceIPv4 "true";\nAcquire::By-Hash "force";\n' > /etc/apt/apt.conf.d/99net
apt-get update -qq
apt-get install -y -qq --no-install-recommends gcc g++ libc6-dev pkg-config ninja-build cmake python3 bison \
  libexpat1-dev libffi-dev hwdata libudev-dev libinput-dev libseat-dev libegl-dev libgles-dev libgbm-dev \
  libxcb1-dev libxcb-dri3-dev libxcb-present-dev libxcb-render0-dev libxcb-render-util0-dev libxcb-shm0-dev \
  libxcb-xfixes0-dev libxcb-xinput-dev libxcb-composite0-dev libxcb-ewmh-dev libxcb-icccm4-dev libxcb-res0-dev \
  libfreetype-dev libfontconfig-dev libharfbuzz-dev libutf8proc-dev libpng-dev libjpeg-turbo8-dev libsystemd-dev \
  libpipewire-0.3-dev libpam0g-dev xwayland patchelf dpkg-dev file squashfs-tools ca-certificates >/dev/null

python3 -m zipfile -e /w/deps/meson-*.whl /opt/meson
printf '#!/bin/sh\nPYTHONPATH=/opt/meson exec python3 -m mesonbuild.mesonmain "$@"\n' > /usr/local/bin/meson
chmod 755 /usr/local/bin/meson
export PYTHONPATH=/opt/meson     # meson runs itself again as python3 -m mesonbuild
P=/usr/lib/xplora-de/lib          # where the private libraries live once installed
X=/w/x                            # their build prefix inside this container
export PKG_CONFIG_PATH=$X/lib/pkgconfig:$X/share/pkgconfig
export LD_LIBRARY_PATH=$X/lib     # build time only (wayland-scanner, tests)
export PATH=$X/bin:$PATH
export CFLAGS="-O2 -pipe -fstack-protector-strong -D_FORTIFY_SOURCE=2" LDFLAGS="-Wl,-O1 -Wl,-z,relro -Wl,-z,now"
ms() { # meson project: dir, options...
  local d=$1; shift
  local b="/w/b-$(basename "$d")"
  [ -e "$b.done" ] && return 0      # already built (only when /w is reused while debugging)
  { meson setup "$b" "$d" --prefix=$X --libdir=lib --buildtype=plain -Db_ndebug=true -Dwerror=false "$@" &&
    ninja -C "$b" install; } >"$b.log" 2>&1 || { tail -40 "$b.log"; echo "FAILED: $d"; exit 1; }
  touch "$b.done"
}
mkdir -p /w/d && cd /w/d
[ -e /w/d/.unpacked ] || for t in /w/deps/*.tar.*; do tar --no-same-owner -xf "$t"; done
[ -e /w/d/.unpacked ] || cp -a /w/deps/fcft /w/deps/libxkbcommon /w/deps/wlroots /w/deps/libliftoff /w/deps/nanosvg .
touch /w/d/.unpacked

ms wayland-1.26.0 -Ddocumentation=false -Dtests=false -Ddtd_validation=false
ms wayland-protocols-1.50 -Dtests=false
ms libdrm-2.4.134 -Dintel=disabled -Dradeon=disabled -Damdgpu=disabled -Dnouveau=disabled -Dvmwgfx=disabled \
  -Domap=disabled -Dexynos=disabled -Dfreedreno=disabled -Dtegra=disabled -Dvc4=disabled -Detnaviv=disabled \
  -Dcairo-tests=disabled -Dman-pages=disabled -Dvalgrind=disabled -Dtests=false -Dinstall-test-programs=false
ms pixman-0.46.4 -Dgtk=disabled -Dlibpng=disabled -Dtests=disabled -Ddemos=disabled
# keyboard layouts and compose files are the distro's (same paths everywhere)
ms libxkbcommon -Denable-docs=false -Denable-tools=false -Denable-x11=false -Denable-xkbregistry=false \
  -Denable-bash-completion=false -Dxkb-config-root=/usr/share/X11/xkb -Dx-locale-root=/usr/share/X11/locale \
  -Dxkb-config-extra-path=/etc/xkb
ms libdisplay-info-0.3.0
ms libliftoff
ms tllist
ms fcft -Dgrapheme-shaping=disabled -Drun-shaping=enabled -Dtest-text-shaping=false -Ddocs=disabled \
  -Dsvg-backend=none -Dexamples=false
ms wlroots -Dexamples=false -Dxwayland=enabled -Dbackends=drm,libinput,x11 -Drenderers=gles2 -Dallocators=gbm \
  -Dsession=enabled -Dcolor-management=disabled -Dxcb-errors=disabled -Dlibliftoff=enabled
# nanosvg: two small static libraries, linked into the programs
cmake -S nanosvg -B /w/b-nanosvg -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=$X -DCMAKE_INSTALL_LIBDIR=lib \
  -DBUILD_SHARED_LIBS=OFF -DCMAKE_POSITION_INDEPENDENT_CODE=ON >/dev/null
cmake --build /w/b-nanosvg >/dev/null && cmake --install /w/b-nanosvg >/dev/null

# ---------------------------------------------------------------- Xplora DE
rm -rf /w/src /w/b /w/stage /w/AppDir /w/shl
cd /w && tar -xzf src.tar.gz && cd src
export LIBRARY_PATH=$X/lib C_INCLUDE_PATH=$X/include
meson setup /w/b --prefix=/usr --libexecdir=lib --sysconfdir=/etc --localstatedir=/var --buildtype=plain \
  -Db_ndebug=true >/w/xde-build.log 2>&1 || { tail -40 /w/xde-build.log; exit 1; }
ninja -C /w/b >>/w/xde-build.log 2>&1 || { grep -E "error|FAILED" /w/xde-build.log | head -40; exit 1; }
DESTDIR=/w/stage ninja -C /w/b install >/dev/null
S=/w/stage
mkdir -p "$S$P"
# every ELF file of the package, then the private libraries they use (copied, real file under the soname)
mapfile -t ELF < <(find "$S/usr" -type f -exec sh -c 'file -b "$1" | grep -q "^ELF" && echo "$1"' _ {} \;)
for f in "${ELF[@]}"; do
  ldd "$f" | awk '/=> \//{print $1" "$3}' | while read -r name path; do
    case "$path" in $X/*|*/libjpeg.so.*) [ -e "$S$P/$name" ] || cp -L "$path" "$S$P/$name" ;; esac
  done
done
# private libraries need each other: repeat until no new one appears
prev=0
while :; do
  cur=$(ls "$S$P" | wc -l); [ "$cur" -eq "$prev" ] && break; prev=$cur
  for f in "$S$P"/*; do ldd "$f" | awk '/=> \//{print $1" "$3}' | while read -r name path; do
    case "$path" in $X/*) [ -e "$S$P/$name" ] || cp -L "$path" "$S$P/$name" ;; esac; done; done
done
for f in "${ELF[@]}"; do
  rel=$(realpath --relative-to="$(dirname "$f")" "$S$P")
  patchelf --set-rpath "\$ORIGIN/$rel" "$f"
done
for f in "$S$P"/*; do patchelf --set-rpath '$ORIGIN' "$f"; done
strip --strip-unneeded "${ELF[@]}" "$S$P"/*
# licenses of what is bundled
L=$S/usr/share/licenses/xplora-de; mkdir -p "$L"
cp /w/src/LICENSE "$L/LICENSE"
cp /w/d/wlroots/LICENSE "$L/wlroots.LICENSE"; cp /w/d/wayland-1.26.0/COPYING "$L/wayland.COPYING"
cp /w/d/libdrm-2.4.134/core-symbols.txt /dev/null 2>&1 || true
cp /w/d/pixman-0.46.4/COPYING "$L/pixman.COPYING"; cp /w/d/libxkbcommon/LICENSE "$L/libxkbcommon.LICENSE"
cp /w/d/libdisplay-info-0.3.0/LICENSE "$L/libdisplay-info.LICENSE"; cp /w/d/libliftoff/LICENSE "$L/libliftoff.LICENSE"
cp /w/d/fcft/LICENSE "$L/fcft.LICENSE"; cp /w/d/nanosvg/LICENSE.txt "$L/nanosvg.LICENSE"
cp /usr/share/doc/libjpeg-turbo8/copyright "$L/libjpeg-turbo.copyright"
cp /w/src/data/fonts/OFL.txt "$L/selawik.OFL.txt"
ls "$S$P" > /w/private-libs.txt

# Debian dependencies, worked out from the system libraries the programs link to
mkdir -p /w/shl/debian && cd /w/shl
printf 'Source: xplora-de\n\nPackage: xplora-de\nArchitecture: amd64\n' > debian/control
dpkg-shlibdeps -O --ignore-missing-info -l"$S$P" "${ELF[@]}" "$S$P"/* 2>/w/shlibdeps.log \
  | sed 's/^shlibs:Depends=//' | tr ',' '\n' | sed 's/^ *//' |
  grep -vE '^(libdrm2|libjpeg8|libpixman-1-0|libwayland-(client|server|cursor)0|libxkbcommon0)( |$)' |
  paste -sd, | sed 's/,/, /g' > /w/deb-depends   # the private copies are inside the package
objdump -T "${ELF[@]}" "$S$P"/* | grep -oE 'GLIBC_[0-9]+\.[0-9]+' | sed 's/GLIBC_//' | sort -V | tail -1 > /w/glibc-min

# ---------------------------------------------------------------- AppDir
# The AppImage carries the same tree plus the libraries a desktop may not have
# (xcb utils, libseat, libinput...), minus the ones that must come from the
# system (glibc, GPU drivers, PAM, D-Bus, fontconfig: see excludelist).
A=/w/AppDir
cp -a "$S" "$A"
rm -rf "$A/etc" "$A/var"            # PAM file, greeter cache: those belong to real installs
install -m755 /w/src/packaging/AppRun "$A/AppRun"
cat > "$A/xplora-de.desktop" <<'DESK'
[Desktop Entry]
Type=Application
Name=Xplora DE
Comment=Lightweight Windows 11 style Wayland desktop
Exec=xde
Icon=xplora-de
Categories=System;
Terminal=false
DESK
cp /w/src/packaging/xplora-de.svg "$A/xplora-de.svg"; ln -s xplora-de.svg "$A/.DirIcon"
EXCL=" $(grep -v '^#' /w/src/packaging/excludelist | sed 's/ *#.*//' | grep -v '^$' | tr '\n' ' ') "
mapfile -t AELF < <(find "$A/usr" -type f -exec sh -c 'file -b "$1" | grep -q "^ELF" && echo "$1"' _ {} \;)
# follow NEEDED entries one level at a time, so an excluded library (libsystemd,
# libpam...) never drags its own dependencies in
abundle() {
  local f=$1 n path
  for n in $(readelf -d "$f" | sed -n 's/.*(NEEDED).*\[\(.*\)\]/\1/p'); do
    case "$EXCL" in *" $n "*) continue ;; esac
    [ -e "$A$P/$n" ] && continue
    path=$(ldd "$f" | awk -v n="$n" '$1==n && $3 ~ /^\// {print $3}')
    [ -n "$path" ] || { echo "cannot find $n for $f"; exit 1; }
    cp -L "$path" "$A$P/$n"
  done
}
for f in "${AELF[@]}"; do abundle "$f"; done
prev=0
while :; do
  cur=$(ls "$A$P" | wc -l); [ "$cur" -eq "$prev" ] && break; prev=$cur
  for f in "$A$P"/*; do abundle "$f"; done
done
for f in "$A$P"/*; do patchelf --set-rpath '$ORIGIN' "$f"; done
strip --strip-unneeded "$A$P"/* 2>/dev/null || true
mkdir -p "$A/usr/share/doc/xplora-de"
ls "$A$P" | while read -r n; do dpkg -S "*/$n" 2>/dev/null | head -1 | cut -d: -f1 || true; done | sort -u |
  while read -r pkg; do dpkg-query -W -f '${Package} ${Version}\n' "$pkg"; done > "$A/usr/share/doc/xplora-de/bundled-packages.txt"
echo "Built from upstream sources: wlroots 0.20.2, wayland 1.26.0, libdrm 2.4.134, pixman 0.46.4, libxkbcommon 1.13.3, libdisplay-info 0.3.0, libliftoff 0.5.0, fcft 3.3.3" \
  >> "$A/usr/share/doc/xplora-de/bundled-packages.txt"
ls "$A$P" > /w/appimage-libs.txt
mksquashfs "$A" /w/AppDir.squashfs -root-owned -noappend -comp zstd -Xcompression-level 19 -quiet -no-progress >/dev/null
